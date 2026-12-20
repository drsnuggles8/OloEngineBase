#pragma once

#include "OloEngine/Renderer/Commands/CommandBucket.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"

#include <algorithm>
#include <span>

namespace OloEngine
{
    // #2115's uploader preserves render-relative records. While this branch
    // is stacked on the earlier uploader, it shifts every input from world
    // space. Remove the conversion when the two stacks share that uploader.
    template<typename Culler>
    inline void ResolveCullMember(InstanceData& member, const GPUSceneDrawLink* link, const glm::vec3& origin)
    {
        const glm::mat4 current = member.Transform;
        const auto source = ApplyInstanceMotion(member, current, current, glm::vec3(0.0f), true, link);
        member.Normal = glm::transpose(glm::inverse(member.Transform));
        if constexpr (!requires { &Culler::PrepareCullInput; })
        {
            if (source == InstanceMotionSource::Linked)
            {
                member.Transform[3] += glm::vec4(origin, 0.0f);
                member.PrevTransform[3] += glm::vec4(origin, 0.0f);
            }
        }
    }

    // Slice the validated parallel streams on the CPU path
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
