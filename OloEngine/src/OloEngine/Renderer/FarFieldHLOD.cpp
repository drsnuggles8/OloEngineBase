#include "OloEnginePCH.h"
#include "OloEngine/Renderer/FarFieldHLOD.h"

#include "OloEngine/Renderer/Commands/RenderCommand.h"
#include "OloEngine/Renderer/LOD.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/VertexArray.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <glm/common.hpp>
#include <glm/geometric.hpp>

namespace OloEngine
{
    namespace
    {
        constexpr f32 kFarDistance = 500.0f;
        constexpr f32 kCellWidth = 2.0f * kFarDistance;
        // Bound both the padding for differently sized sections and the
        // working set as a view moves. Over budget, retain ordinary instances.
        constexpr u32 kViewBytes = 16u * 1024u * 1024u;
        constexpr u32 kClusterBytes = 4u * 1024u * 1024u;
    } // namespace

    FarFieldGeometry MergeFarFieldSections(std::span<const FarFieldSection> sections, u32 byteBudget)
    {
        if (sections.size() < 2 || sections.size() > CommandBucketConfig::kMaxDispatchableMeshInstances)
            return {};

        // Keep the vertex order and the actual indexed triangles. Re-running
        // mesh optimization on the combined buffer would move vertices across
        // section boundaries and change which transform a triangle reads.
        // A shift of zero is reserved for ordinary instancing.
        u64 totalIndices = 0;
        for (const auto& section : sections)
        {
            if (section.Indices.empty() || section.Indices.size() % 3 != 0 ||
                section.Indices.size() > byteBudget / sizeof(u32) - totalIndices)
                return {};
            totalIndices += section.Indices.size();
        }

        u32 maxVertices = 2;
        TArray<u32> starts;
        starts.Reserve(static_cast<i32>(sections.size()));
        for (const auto& section : sections)
        {
            const auto [first, last] = std::ranges::minmax(section.Indices);
            if (last >= section.Vertices.size() || last - first >= byteBudget / sizeof(Vertex))
                return {};
            starts.Add(first);
            maxVertices = std::max(maxVertices, last - first + 1);
        }

        const u32 stride = std::bit_ceil(maxVertices);
        const u64 vertexCount = sections.size() * stride;
        if (vertexCount * sizeof(Vertex) + totalIndices * sizeof(u32) > byteBudget)
            return {};

        FarFieldGeometry result;
        result.VertexShift = static_cast<u32>(std::countr_zero(stride));
        result.Vertices.SetNumZeroed(static_cast<i32>(vertexCount));
        result.Indices.Reserve(static_cast<i32>(totalIndices));
        for (i32 i = 0, count = starts.Num(); i < count; ++i)
        {
            const auto& section = sections[static_cast<sizet>(i)];
            const u32 base = static_cast<u32>(i) * stride;
            const u32 first = starts[i];
            for (const u32 index : section.Indices)
            {
                const u32 merged = base + (index - first);
                result.Vertices[static_cast<i32>(merged)] = section.Vertices[index];
                result.Indices.Add(merged);
            }
        }
        return result;
    }

    void FarFieldHLOD::BeginView(const CommandBucketConfig& config)
    {
        m_Enabled = config.EnableBatching && config.EnableFarFieldHLOD;
        m_Candidates.Empty(); // reuse the high-water allocation across views
        for (auto it = m_Cache.begin(); it != m_Cache.end();)
        {
            if (it->second.Used)
            {
                it->second.Used = false;
                ++it;
            }
            else
            {
                m_Bytes -= it->second.Bytes;
                it = m_Cache.erase(it);
            }
        }
    }

    void FarFieldHLOD::Clear()
    {
        m_Candidates.Reset();
        m_Cache.clear();
        m_Bytes = 0;
    }

    i32 FarFieldHLOD::Stage(const Ref<MeshSource>& source, const glm::mat4& model, const LODViewParams& view)
    {
        if (!m_Enabled || !source || source->HasSkeleton() || source->IsSourceRigged() || source->HasMorphTargets() ||
            source->HasLightmapUVs() || !source->IsBuilt())
            return -1;

        const auto center = glm::vec3(model * glm::vec4(source->GetBoundingBox().GetCenter(), 1.0f));
        const f32 distance = glm::length(center - view.ViewPosition);
        if (!std::isfinite(distance) || distance < kFarDistance)
            return -1;

        // A cell is centred at the origin too, so a village around (0,0)
        // doesn't split four ways. All children were independently culled.
        const glm::vec3 cell = glm::floor(center / kCellWidth + 0.5f);
        if (std::abs(cell.x) >= 2147483648.0f || std::abs(cell.z) >= 2147483648.0f)
            return -1;
        return m_Candidates.Add(FarFieldCandidate{ source, { static_cast<i32>(cell.x), static_cast<i32>(cell.z) } });
    }

    const FarFieldHLOD::Cluster* FarFieldHLOD::Resolve(std::span<const CommandPacket* const> packets, const TArray64<sizet>& members)
    {
        // Only geometry and its order belong in the key. As an entity moves or
        // its ID is reused, the current bucket still supplies all instance data.
        TArray<Range> ranges;
        ranges.Reserve(static_cast<i32>(members.Num()));
        u64 hash = 14695981039346656037ull;
        for (const sizet index : members)
        {
            const auto* draw = packets[index]->GetCommandData<DrawMeshCommand>();
            ranges.Add(Range{ draw->vertexArrayID, draw->baseIndex, draw->indexCount });
            hash = (hash ^ RHI::HashKey(draw->vertexArrayID)) * 1099511628211ull;
            hash = (hash ^ draw->baseIndex) * 1099511628211ull;
            hash = (hash ^ draw->indexCount) * 1099511628211ull;
        }

        auto [it, inserted] = m_Cache.try_emplace(hash);
        auto& cluster = it->second;
        if (inserted)
        {
            // The first observation only nominates a cluster. Don't build
            // proxies for transient cuts as the camera travels through a cell.
            cluster.Ranges = MoveTemp(ranges);
            cluster.Used = true;
            return nullptr;
        }
        if (cluster.Ranges != ranges)
            return nullptr;
        const bool seenThisView = cluster.Used;
        cluster.Used = true;
        if (cluster.Proxy)
            return &cluster;
        // A cluster that exceeds the cap cannot become cheaper while its
        // ordered ranges stay the same. Retry a view-budget refusal only
        // after another cluster retires and more storage becomes available.
        const u32 budget = std::min(kClusterBytes, kViewBytes - m_Bytes);
        if (seenThisView || budget <= cluster.RejectedBudget)
            return nullptr;

        TArray<FarFieldSection> sections;
        sections.Reserve(static_cast<i32>(members.Num()));
        for (const sizet index : members)
        {
            const auto* packet = packets[index];
            const auto* draw = packet->GetCommandData<DrawMeshCommand>();
            const auto& source = m_Candidates[draw->farFieldCandidate].Source;
            const auto& indices = source->GetIndices();
            const auto& vertices = source->GetVertices();
            const auto size = static_cast<u32>(indices.Num());
            if (draw->indexCount == 0 || draw->baseIndex > size || draw->indexCount > size - draw->baseIndex)
                return nullptr;
            sections.Add(FarFieldSection{ { vertices.GetData(), static_cast<sizet>(vertices.Num()) },
                                          { indices.GetData() + draw->baseIndex, draw->indexCount } });
        }
        auto geometry = MergeFarFieldSections({ sections.GetData(), static_cast<sizet>(sections.Num()) }, budget);
        if (geometry.Indices.IsEmpty())
        {
            cluster.RejectedBudget = budget;
            return nullptr;
        }

        const auto vertexCount = static_cast<u32>(geometry.Vertices.Num());
        const auto indexCount = static_cast<u32>(geometry.Indices.Num());
        auto proxy = Ref<MeshSource>::Create(MoveTemp(geometry.Vertices), MoveTemp(geometry.Indices));
        Submesh part;
        part.m_VertexCount = vertexCount;
        part.m_IndexCount = indexCount;
        proxy->AddSubmesh(part);
        proxy->SetPreOptimized(true);
        proxy->Build();
        if (!proxy->GetVertexArray())
            return nullptr;
        cluster.Bytes = static_cast<u32>(vertexCount * sizeof(Vertex) + indexCount * sizeof(u32));
        m_Bytes += cluster.Bytes;
        cluster.VertexShift = geometry.VertexShift;
        // The VAO owns its buffers. Drop the temporary CPU vertex/index
        // and bone arrays as soon as the upload is complete.
        cluster.IndexCount = indexCount;
        cluster.Proxy = proxy->GetVertexArray();
        return &cluster;
    }

    void FarFieldHLOD::Merge(CommandBucket::InstanceGroupMap& groups, std::span<const CommandPacket* const> packets, u32 maxInstances)
    {
        if (m_Candidates.Num() < 2)
            return;

        // Ordinary instancing retains the first packet's sort key and emits
        // the other instances in submission order. Only that first packet
        // participates in the subsequent sort.
        struct Slot
        {
            const InstanceGroupKey* Eligible = nullptr;
            bool Follower = false;
        };
        TArray64<Slot> slots;
        slots.SetNum(static_cast<i64>(packets.size()));
        sizet eligibleGroups = 0;
        for (const auto& [key, members] : groups)
        {
            // Match the bucket's cap. Excess members keep their own draws.
            const i64 batched = std::min<i64>(members.Num(), maxInstances);
            for (i64 i = 1; i < batched; ++i)
                slots[members[i]].Follower = true;
            if (key.blendOrderKey != 0 || key.bonePaletteID != 0 || members.IsEmpty())
                continue;
            const i32 first = packets[members[0]]->GetCommandData<DrawMeshCommand>()->farFieldCandidate;
            if (!m_Candidates.IsValidIndex(first))
                continue;

            const glm::ivec2 cell = m_Candidates[first].Cell;
            const auto compatible = [&](sizet index)
            {
                const auto* packet = packets[index];
                const auto* draw = packet->GetCommandData<DrawMeshCommand>();
                if (!m_Candidates.IsValidIndex(draw->farFieldCandidate))
                    return false;
                const auto& candidate = m_Candidates[draw->farFieldCandidate];
                return candidate.Cell.x == cell.x && candidate.Cell.y == cell.y &&
                       draw->lightmapScaleOffset.x <= 0.0f && packet->GetMetadata().m_GroupID == 0;
            };
            if (!std::ranges::all_of(members, compatible))
                continue;
            slots[members[0]].Eligible = &key;
            ++eligibleGroups;
        }

        if (eligibleGroups < 2)
            return;

        // Keep every other packet as a barrier. Even opaque draws can tie
        // at the same depth and writing a different ID first changes picking.
        TArray64<sizet> order;
        order.Reserve(static_cast<i64>(groups.size()));
        for (sizet index = 0, count = packets.size(); index < count; ++index)
            if (packets[index] && !slots[index].Follower)
                order.Add(index);
        order.Sort([&](sizet lhs, sizet rhs)
                   {
                       const u64 a = packets[lhs]->GetMetadata().m_SortKey.GetKey();
                       const u64 b = packets[rhs]->GetMetadata().m_SortKey.GetKey();
                       return a == b ? lhs < rhs : a < b; });

        const auto cellOf = [&](sizet index)
        {
            return m_Candidates[packets[index]->GetCommandData<DrawMeshCommand>()->farFieldCandidate].Cell;
        };
        for (i64 next = 0, count = order.Num(); next < count;)
        {
            const i64 begin = next++;
            const sizet head = order[begin];
            if (!slots[head].Eligible)
                continue;
            auto merged = *slots[head].Eligible;
            const auto cell = cellOf(head);
            while (next < count)
            {
                const sizet index = order[next];
                const auto* key = slots[index].Eligible;
                if (!key || key->materialDataIndex != merged.materialDataIndex ||
                    key->renderStateIndex != merged.renderStateIndex || cellOf(index) != cell)
                    break;
                ++next;
            }
            if (next - begin < 2)
                continue;

            // Both the geometry and all instance streams consume this order.
            // Sorting the individual packet indices would undo the depth sort
            // and could interleave members of two existing instance batches.
            TArray64<sizet> members;
            for (i64 i = begin; i < next; ++i)
                members.Append(groups.at(*slots[order[i]].Eligible));
            if (static_cast<u64>(members.Num()) > maxInstances)
                continue;

            const Cluster* cluster = Resolve(packets, members);
            if (!cluster)
                continue;

            merged.vertexArrayID = cluster->Proxy->GetRHIHandle();
            merged.baseIndex = 0;
            merged.indexCount = cluster->IndexCount;
            merged.vertexShift = cluster->VertexShift;
            for (i64 i = begin; i < next; ++i)
                groups.erase(*slots[order[i]].Eligible);
            groups.emplace(merged, MoveTemp(members));
        }
    }
} // namespace OloEngine
