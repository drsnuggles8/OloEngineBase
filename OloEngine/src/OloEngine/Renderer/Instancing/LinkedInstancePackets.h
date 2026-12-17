#pragma once

#include "OloEngine/Renderer/Commands/CommandBucket.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"

#include <algorithm>
#include <span>

namespace OloEngine
{
    // Linked draws take the CPU path. Slice the validated parallel streams
    // before culling so each packet uses the same local indices for all lanes.
    template<typename Submit>
    [[nodiscard]] bool ForEachLinkedInstancePacket(std::span<const InstanceData> instances, std::span<const u32> links, Submit submit)
    {
        if (instances.size() != links.size())
            return false;
        constexpr sizet limit = CommandBucketConfig::kMaxDispatchableMeshInstances;
        while (!instances.empty())
        {
            const auto count = std::min(limit, instances.size());
            submit(instances.first(count), links.first(count));
            instances = instances.subspan(count);
            links = links.subspan(count);
        }
        return true;
    }
} // namespace OloEngine
