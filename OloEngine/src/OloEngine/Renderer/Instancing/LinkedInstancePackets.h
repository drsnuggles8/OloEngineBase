#pragma once

#include "OloEngine/Renderer/Commands/CommandBucket.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"
#include "OloEngine/Renderer/TransformHandedness.h"
#include "OloEngine/Containers/Array.h"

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

    // Submits the plain and the mirrored members of a batch apart, each in its own
    // order with its own links. Returns false, and submits nothing, for a batch whose
    // members all have the same handedness.
    template<typename Submit>
    [[nodiscard]] bool SplitMixedHandedness(std::span<const InstanceData> instances, std::span<const u32> links, Submit submit)
    {
        if (instances.empty() || instances.size() != links.size())
            return false;
        const bool first = MirrorsWinding(instances.front().Transform);
        if (std::ranges::all_of(instances, [first](const InstanceData& member)
                                { return MirrorsWinding(member.Transform) == first; }))
            return false;

        for (const bool mirrored : { false, true })
        {
            TArray<InstanceData> members;
            TArray<u32> memberLinks;
            for (sizet i = 0; i < instances.size(); ++i)
            {
                if (MirrorsWinding(instances[i].Transform) != mirrored)
                    continue;
                members.Add(instances[i]);
                memberLinks.Add(links[i]);
            }
            submit(std::span<const InstanceData>(members.GetData(), static_cast<sizet>(members.Num())),
                   std::span<const u32>(memberLinks.GetData(), static_cast<sizet>(memberLinks.Num())));
        }
        return true;
    }

    // Submits a batch once per level of detail its members take (`levelOf`), the closest level
    // first, each with its members in their own order and their own links (#2354). A batch on one
    // level is submitted as it is, without a copy.
    template<typename LevelOf, typename Submit>
    void ForEachInstanceLevel(std::span<const InstanceData> instances, std::span<const u32> links, LevelOf levelOf, Submit submit)
    {
        if (instances.empty() || instances.size() != links.size())
            return;
        TArray<i32> levels;
        levels.Reserve(static_cast<i32>(instances.size()));
        for (const InstanceData& member : instances)
            levels.Add(levelOf(member));
        const auto [lowest, highest] = std::minmax_element(levels.GetData(), levels.GetData() + levels.Num());
        const i32 first = *lowest;
        const i32 last = *highest;
        if (first == last)
        {
            submit(first, instances, links);
            return;
        }
        TArray<InstanceData> members;
        TArray<u32> memberLinks;
        for (i32 level = first; level <= last; ++level)
        {
            members.Reset();
            memberLinks.Reset();
            for (sizet i = 0; i < instances.size(); ++i)
            {
                if (levels[static_cast<i32>(i)] != level)
                    continue;
                members.Add(instances[i]);
                memberLinks.Add(links[i]);
            }
            if (members.IsEmpty())
                continue;
            submit(level, std::span<const InstanceData>(members.GetData(), static_cast<sizet>(members.Num())),
                   std::span<const u32>(memberLinks.GetData(), static_cast<sizet>(memberLinks.Num())));
        }
    }
} // namespace OloEngine
