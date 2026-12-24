#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Crowd/CrowdGeometry.h"
#include "OloEngine/Core/LaunchTimeline.h"
#include "OloEngine/Renderer/Crowd/CrowdCull.h"
#include "OloEngine/Renderer/Crowd/CrowdPoseStore.h"

#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Task/ParallelFor.h"

#include <meshoptimizer.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <limits>

namespace OloEngine
{
    namespace
    {
        // At the default 32-pixel handover, 2.5% of the part's extent is
        // below one pixel. The simplifier can keep more triangles to meet it.
        constexpr f32 kMidSimplificationError = 0.025f;

        void CopyMaterialTable(const MeshSource& source, MeshSource& result)
        {
            for (const auto& [slot, handle] : source.GetMaterials())
                result.SetMaterial(slot, handle);
            TArray<Ref<Material>> materials;
            for (const auto& material : source.GetImportedMaterials())
                materials.Add(material);
            result.SetImportedMaterials(MoveTemp(materials));
        }

        // An unindexed triangle soup such as Fox can still be reconnected if
        // every vertex stream matches. Each output names an original corner
        // of this part. Keep the original indices for morphs, whose sparse or
        // dense per-target deltas aren't part of this equality comparison.
        void WeldIdenticalCorners(const MeshSource& source, const u32* indices, u32 indexCount, TArray<u32>& welded)
        {
            if (source.HasMorphTargets())
                return;
            const auto& vertices = source.GetVertices();
            const auto& bones = source.GetBoneInfluences();
            const auto& uv2 = source.GetLightmapUVs();
            if ((!bones.IsEmpty() && bones.Num() != vertices.Num()) || (!uv2.IsEmpty() && uv2.Num() != vertices.Num()))
                return;
            std::array<meshopt_Stream, 3> streams{ meshopt_Stream{ vertices.GetData(), sizeof(Vertex), sizeof(Vertex) } };
            sizet streamCount = 1;
            if (!bones.IsEmpty())
                streams[streamCount++] = { bones.GetData(), sizeof(BoneInfluence), sizeof(BoneInfluence) };
            if (!uv2.IsEmpty())
                streams[streamCount++] = { uv2.GetData(), sizeof(glm::vec2), sizeof(glm::vec2) };
            welded.SetNum(static_cast<i32>(indexCount));
            meshopt_generateShadowIndexBufferMulti(welded.GetData(), indices, indexCount, vertices.Num(), streams.data(), streamCount);
        }

        bool AppendMidIndices(const MeshSource& source, const Submesh& part, TArray<u32>& result)
        {
            const auto vertexCount = static_cast<u32>(source.GetVertices().Num());
            const auto indexCount = static_cast<u32>(source.GetIndices().Num());
            if (part.m_BaseVertex > vertexCount || part.m_VertexCount > vertexCount - part.m_BaseVertex ||
                part.m_BaseIndex > indexCount || part.m_IndexCount > indexCount - part.m_BaseIndex ||
                part.m_IndexCount % 3u != 0u)
                return false;
            if (part.m_IndexCount == 0)
                return true;

            const u32* indices = source.GetIndices().GetData() + part.m_BaseIndex;
            for (u32 i = 0; i < part.m_IndexCount; ++i)
            {
                const u32 global = indices[i];
                if (global < part.m_BaseVertex || global - part.m_BaseVertex >= part.m_VertexCount)
                    return false;
            }

            // Vertex's interleaved Normal and TexCoord provide five scalar
            // attributes. Sparse mode fits the error scale to this part; the
            // default topology rules retain each seam's separate wedges.
            const auto* vertices = source.GetVertices().GetData();
            TArray<u32> welded;
            WeldIdenticalCorners(source, indices, part.m_IndexCount, welded);
            constexpr std::array<f32, 5> weights{ 0.5f, 0.5f, 0.5f, 1.0f, 1.0f };
            const u32 target = 3u * std::max(1u, part.m_IndexCount / 12u);
            TArray<u32> reduced(static_cast<i32>(part.m_IndexCount));
            const sizet count = meshopt_simplifyWithAttributes(
                reduced.GetData(), welded.IsEmpty() ? indices : welded.GetData(), part.m_IndexCount, &vertices[0].Position.x, vertexCount, sizeof(Vertex),
                &vertices[0].Normal.x, sizeof(Vertex), weights.data(), weights.size(), nullptr, target,
                kMidSimplificationError, meshopt_SimplifySparse | meshopt_SimplifyErrorClamped, nullptr);
            if (count > 0 && count < part.m_IndexCount)
                result.Append(reduced.GetData(), static_cast<i32>(count));
            else
                result.Append(indices, static_cast<i32>(part.m_IndexCount));
            return true;
        }

        // The streams one tier draws. Every posed copy of the geometry (vertex
        // frames, ray proxies) stores each vertex once per pose, so a vertex
        // that simplification dropped would be paid for nine times a clip.
        struct CompactStreams
        {
            TArray<Vertex> Vertices;
            TArray<BoneInfluence> Influences;
            TArray<glm::vec2> LightmapUVs;
        };

        // Keeps the vertices each part's indices name, in their original
        // order, and moves the parts and `indices` to them.
        CompactStreams KeepDrawnVertices(const MeshSource& source, TArray<Submesh>& parts, TArray<u32>& indices)
        {
            const auto& vertices = source.GetVertices();
            const auto& influences = source.GetBoneInfluences();
            const auto& lightmapUVs = source.GetLightmapUVs();
            const bool skinned = influences.Num() == vertices.Num();
            const bool lightmapped = lightmapUVs.Num() == vertices.Num();
            CompactStreams kept;
            for (Submesh& part : parts)
            {
                constexpr u32 kDropped = std::numeric_limits<u32>::max();
                TArray<u32> moved;
                moved.Init(kDropped, static_cast<i32>(part.m_VertexCount));
                for (u32 i = 0; i < part.m_IndexCount; ++i)
                    moved[static_cast<i32>(indices[static_cast<i32>(part.m_BaseIndex + i)] - part.m_BaseVertex)] = 0;
                const u32 base = static_cast<u32>(kept.Vertices.Num());
                for (u32 local = 0; local < part.m_VertexCount; ++local)
                {
                    if (moved[static_cast<i32>(local)] == kDropped)
                        continue;
                    const i32 vertex = static_cast<i32>(part.m_BaseVertex + local);
                    moved[static_cast<i32>(local)] = static_cast<u32>(kept.Vertices.Num());
                    kept.Vertices.Add(vertices[vertex]);
                    if (skinned)
                        kept.Influences.Add(influences[vertex]);
                    if (lightmapped)
                        kept.LightmapUVs.Add(lightmapUVs[vertex]);
                }
                for (u32 i = 0; i < part.m_IndexCount; ++i)
                {
                    u32& index = indices[static_cast<i32>(part.m_BaseIndex + i)];
                    index = moved[static_cast<i32>(index - part.m_BaseVertex)];
                }
                part.m_BaseVertex = base;
                part.m_VertexCount = static_cast<u32>(kept.Vertices.Num()) - base;
            }
            return kept;
        }

        bool HasPaletteFrames(const CrowdClip& clip)
        {
            return clip.FrameCount > 0 && clip.BoneCount > 0 && clip.BoneCount <= UBOStructures::AnimationConstants::MAX_BONES &&
                   static_cast<u64>(clip.FrameCount) * clip.RecordsPerFrame() <= static_cast<u64>(clip.Atlas.Num());
        }

        struct DeformedVertex
        {
            glm::vec4 Position;
            glm::vec3 Normal;
            bool Skinned;
        };

        // Mirrors OloDeformSkinnedVertex. Keep the homogeneous weight sum
        // and the full transformed normal through frame interpolation.
        bool DeformCrowdVertex(const Vertex& vertex, const BoneInfluence& influence, const CrowdClip& clip, u32 frame,
                               DeformedVertex& sample)
        {
            const auto& weights = influence.m_Weights;
            const f32 totalWeight = weights[0] + weights[1] + weights[2] + weights[3];
            if (!std::isfinite(totalWeight))
                return false;
            sample = { glm::vec4(vertex.Position, 1.0f), vertex.Normal, totalWeight > 0.001f };
            if (sample.Skinned)
            {
                glm::mat4 skin(0.0f);
                for (u32 i = 0; i < 4; ++i)
                {
                    const u32 bone = influence.m_BoneIDs[i];
                    if (bone < clip.BoneCount)
                        skin += clip.Bone(frame, bone) * weights[i];
                }
                sample.Position = skin * sample.Position;
                sample.Normal = glm::mat3(skin) * sample.Normal;
            }
            return Math::IsFinite(sample.Position) && Math::IsFinite(sample.Normal);
        }

        bool SkinProxyVertex(Vertex& vertex, const BoneInfluence& influence, const CrowdClip& clip, u32 frame)
        {
            DeformedVertex sample;
            if (!DeformCrowdVertex(vertex, influence, clip, frame, sample))
                return false;
            if (!sample.Skinned)
                return true;
            if (std::abs(sample.Position.w) < 1e-8f)
                return false;
            // The rigid mesh stores Euclidean xyz for its later model transform.
            vertex.Position = glm::vec3(sample.Position) / sample.Position.w;
            const f32 lengthSquared = glm::dot(sample.Normal, sample.Normal);
            if (lengthSquared > 1e-12f)
                vertex.Normal = sample.Normal * glm::inversesqrt(lengthSquared);
            return true;
        }
    } // namespace

    Ref<MeshSource> MakeCrowdMidGeometry(const Ref<MeshSource>& source)
    {
        const LaunchTimeline::ScopedActivity bake(LaunchTimeline::Activity::Crowd);
        if (!source || source->GetSubmeshes().IsEmpty())
            return source;
        auto parts = source->GetSubmeshes();
        // Simplification uses only the original streams. Keep mesh uploads,
        // material order and absolute index offsets on the calling thread.
        TArray<TArray<u32>> reduced;
        reduced.SetNum(parts.Num());
        std::atomic_bool invalid = false;
        ParallelFor("CrowdMidParts", parts.Num(), [&](i32 i)
                    {
            if (!AppendMidIndices(*source, parts[i], reduced[i]))
                invalid.store(true, std::memory_order_relaxed); });
        if (invalid.load(std::memory_order_relaxed))
            return source;
        TArray<u32> indices;
        for (i32 i = 0; i < parts.Num(); ++i)
        {
            parts[i].m_BaseIndex = static_cast<u32>(indices.Num());
            parts[i].m_IndexCount = static_cast<u32>(reduced[i].Num());
            indices.Append(reduced[i]);
        }
        if (indices.Num() >= source->GetIndices().Num())
            return source;

        // Morph deltas address the source's vertices, so a morphing mesh keeps
        // all of them. The crowd draws such a mesh without posed copies.
        CompactStreams streams;
        if (source->HasMorphTargets())
            streams = { TArray<Vertex>(source->GetVertices()), TArray<BoneInfluence>(source->GetBoneInfluences()),
                        TArray<glm::vec2>(source->GetLightmapUVs()) };
        else
            streams = KeepDrawnVertices(*source, parts, indices);
        auto result = Ref<MeshSource>::Create(MoveTemp(streams.Vertices), MoveTemp(indices));
        result->SetSkeleton(source->GetSkeletonRef());
        result->GetBoneInfo() = source->GetBoneInfo();
        result->GetBoneInfluences() = MoveTemp(streams.Influences);
        result->SetMorphTargets(source->GetMorphTargets());
        result->GetLightmapUVs() = MoveTemp(streams.LightmapUVs);
        result->SetSourceIsRigged(source->IsSourceRigged());
        result->SetSubmeshes(parts);
        CopyMaterialTable(*source, *result);
        // The indices above address the vertex, bone and morph streams in this
        // order. Keep that correspondence through GPU upload.
        result->SetPreOptimized(true);
        result->Build();
        return result;
    }

    Ref<MeshSource> BakeCrowdProxy(const Ref<MeshSource>& geometry, const CrowdClip& clip, u32 frame)
    {
        const LaunchTimeline::ScopedActivity bake(LaunchTimeline::Activity::Crowd);
        if (!geometry || frame >= clip.FrameCount || !HasPaletteFrames(clip))
            return nullptr;
        TArray<Vertex> vertices(geometry->GetVertices());
        const auto& influences = geometry->GetBoneInfluences();
        if (vertices.IsEmpty() || influences.Num() != vertices.Num() || geometry->GetIndices().IsEmpty())
            return nullptr;
        const i32 vertexCount = vertices.Num();
        std::atomic_bool invalid = false;
        ParallelFor("CrowdProxyVertices", vertexCount, 2048, [&](i32 i)
                    {
            if (!SkinProxyVertex(vertices[i], influences[i], clip, frame))
                invalid.store(true, std::memory_order_relaxed); });
        if (invalid.load(std::memory_order_relaxed))
            return nullptr;

        auto proxy = Ref<MeshSource>::Create(MoveTemp(vertices), TArray<u32>(geometry->GetIndices()));
        auto parts = geometry->GetSubmeshes();
        for (Submesh& part : parts)
            part.m_IsRigged = false;
        proxy->GetBoneInfluences().Reset();
        proxy->GetLightmapUVs() = geometry->GetLightmapUVs();
        proxy->SetSubmeshes(parts);
        CopyMaterialTable(*geometry, *proxy);
        proxy->SetPreOptimized(true);
        proxy->Build();
        return proxy;
    }

    TArray<Ref<MeshSource>> BakeCrowdProxies(const Ref<MeshSource>& midTier, const Ref<MeshSource>& farTier, const CrowdClip& coarse)
    {
        TArray<Ref<MeshSource>> proxies;
        proxies.Reserve(static_cast<i32>(CrowdProxyCount));
        for (const Ref<MeshSource>& tier : { midTier, farTier })
            for (u32 pose = 0; pose <= CrowdCoarseIntervals; ++pose)
            {
                auto proxy = BakeCrowdProxy(tier, coarse, pose);
                if (!proxy || proxy->GetSubmeshes().IsEmpty())
                    return {};
                proxies.Add(MoveTemp(proxy));
            }
        return proxies;
    }

    CrowdVertexFrames BakeCrowdVertexFrames(const MeshSource& geometry, u32 submeshIndex, const CrowdClip& clip, u32 maxRecords)
    {
        const LaunchTimeline::ScopedActivity bake(LaunchTimeline::Activity::Crowd);
        const auto& parts = geometry.GetSubmeshes();
        const auto& vertices = geometry.GetVertices();
        const auto& influences = geometry.GetBoneInfluences();
        if (!HasPaletteFrames(clip) || submeshIndex >= static_cast<u32>(parts.Num()) || influences.Num() != vertices.Num())
            return {};

        const Submesh& part = parts[submeshIndex];
        const u32 vertexCount = static_cast<u32>(vertices.Num());
        const auto& indices = geometry.GetIndices();
        const u32 indexCount = static_cast<u32>(indices.Num());
        if (part.m_VertexCount == 0 || part.m_BaseVertex > vertexCount || part.m_VertexCount > vertexCount - part.m_BaseVertex ||
            part.m_IndexCount == 0 || part.m_BaseIndex > indexCount || part.m_IndexCount > indexCount - part.m_BaseIndex || part.m_IndexCount % 3u != 0)
            return {};
        // The shader derives the record directly from the absolute draw
        // vertex. An index outside this part would read another sample.
        for (u32 i = 0; i < part.m_IndexCount; ++i)
        {
            const u32 index = indices[part.m_BaseIndex + i];
            if (index < part.m_BaseVertex || index - part.m_BaseVertex >= part.m_VertexCount)
                return {};
        }

        const u32 stride = 1u + (part.m_VertexCount + 3u) / 4u;
        const u64 count = static_cast<u64>(clip.FrameCount) * stride;
        if (count > maxRecords || count > static_cast<u64>(std::numeric_limits<i32>::max()))
            return {};
        CrowdVertexFrames baked;
        baked.RecordsPerFrame = stride;
        baked.Records.SetNum(static_cast<i32>(count));
        // Each frame owns a header and a disjoint range of packed vertices.
        // A bad sample rejects the entire table after all writes have joined.
        std::atomic_bool invalid = false;
        const i32 framesPerTask = static_cast<i32>(std::max(1u, 2048u / part.m_VertexCount));
        ParallelFor("CrowdVertexFrames", static_cast<i32>(clip.FrameCount), framesPerTask, [&](i32 frameIndex)
                    {
            const u32 frame = static_cast<u32>(frameIndex);
            const u32 first = frame * stride;
            baked.Records[first].CrowdPose = { part.m_BaseVertex, stride, 0u, 0u };
            for (u32 local = 0; local < part.m_VertexCount; ++local)
            {
                const u32 vertex = part.m_BaseVertex + local;
                auto& record = baked.Records[first + 1u + local / 4u];
                const u32 lane = local % 4u;
                DeformedVertex sample;
                if (!DeformCrowdVertex(vertices[vertex], influences[vertex], clip, frame, sample))
                {
                    invalid.store(true, std::memory_order_relaxed);
                    return;
                }
                record.Transform[lane] = sample.Position;
                record.Normal[lane] = glm::vec4(sample.Normal, 0.0f);
            } });
        if (invalid.load(std::memory_order_relaxed))
            return {};
        return baked;
    }

    CrowdStoredVertices BakeCrowdStoredVertices(const MeshSource& geometry, const CrowdClip& clip)
    {
        const LaunchTimeline::ScopedActivity bake(LaunchTimeline::Activity::Crowd);
        const auto& vertices = geometry.GetVertices();
        const auto& influences = geometry.GetBoneInfluences();
        const u32 vertexCount = static_cast<u32>(vertices.Num());
        if (!HasPaletteFrames(clip) || vertexCount == 0u || influences.Num() != vertices.Num() ||
            static_cast<u64>(vertexCount) * clip.FrameCount > static_cast<u64>(std::numeric_limits<i32>::max()))
            return {};

        // Pose every frame first: all of them share the bound that quantises them.
        TArray<CrowdPosedVertex> posed;
        posed.SetNum(static_cast<i32>(vertexCount * clip.FrameCount));
        std::atomic_bool invalid = false;
        const i32 framesPerTask = static_cast<i32>(std::max(1u, 2048u / vertexCount));
        ParallelFor("CrowdStoredVertices", static_cast<i32>(clip.FrameCount), framesPerTask, [&](i32 frame)
                    {
            for (u32 vertex = 0; vertex < vertexCount; ++vertex)
            {
                DeformedVertex sample;
                // The packed position has no homogeneous coordinate.
                if (!DeformCrowdVertex(vertices[static_cast<i32>(vertex)], influences[static_cast<i32>(vertex)], clip, static_cast<u32>(frame), sample) ||
                    std::abs(sample.Position.w - 1.0f) > 1.0e-4f)
                {
                    invalid.store(true, std::memory_order_relaxed);
                    return;
                }
                posed[static_cast<i32>(static_cast<u32>(frame) * vertexCount + vertex)] = { glm::vec3(sample.Position), sample.Normal };
            } });
        if (invalid.load(std::memory_order_relaxed))
            return {};

        CrowdVertexBound bound{ posed[0].Position, posed[0].Position, 0.0f };
        for (const CrowdPosedVertex& vertex : posed)
        {
            bound.NormalReach = std::max({ bound.NormalReach, std::abs(vertex.Normal.x), std::abs(vertex.Normal.y), std::abs(vertex.Normal.z) });
            bound.Min = glm::min(bound.Min, vertex.Position);
            bound.Extent = glm::max(bound.Extent, vertex.Position);
        }
        bound.Extent -= bound.Min;

        CrowdStoredVertices table;
        table.Stride = CrowdStoreLayout::VertexRecords(vertexCount);
        table.Records.SetNum(static_cast<i32>(clip.FrameCount * table.Stride));
        for (u32 frame = 0; frame < clip.FrameCount; ++frame)
        {
            const u32 first = frame * table.Stride;
            InstanceData& header = table.Records[static_cast<i32>(first)];
            header.CrowdPose = { table.Stride, vertexCount, 0u, 0u };
            header.Color = glm::vec4(bound.Min, 0.0f);
            header.LightmapScaleOffset = glm::vec4(CrowdPositionStep(bound), CrowdNormalStep(bound));
            for (u32 vertex = 0; vertex < vertexCount; ++vertex)
            {
                InstanceData& record = table.Records[static_cast<i32>(first + 1u + vertex / CrowdStoreLayout::kVerticesPerRecord)];
                const auto column = static_cast<i32>(vertex % CrowdStoreLayout::kVerticesPerRecord / 4u);
                const auto component = static_cast<i32>(vertex % 4u);
                const auto words = PackCrowdVertex(posed[static_cast<i32>(frame * vertexCount + vertex)], bound);
                record.Transform[column][component] = std::bit_cast<f32>(words[0]);
                record.Normal[column][component] = std::bit_cast<f32>(words[1]);
                record.PrevTransform[column][component] = std::bit_cast<f32>(words[2]);
            }
        }
        return table;
    }

    bool MeasureCrowdPoseBounds(const MeshSource& source, u32 boneCount, CrowdPoseBounds& out)
    {
        const auto& vertices = source.GetVertices();
        const auto& influences = source.GetBoneInfluences();
        if (vertices.IsEmpty() || influences.Num() != vertices.Num())
            return false;
        out.Rest = BoundingBox(vertices[0].Position, vertices[0].Position);
        out.Bones.Init(BoundingBox(glm::vec3(std::numeric_limits<f32>::max()), glm::vec3(std::numeric_limits<f32>::lowest())), static_cast<i32>(boneCount));
        for (i32 i = 0; i < vertices.Num(); ++i)
        {
            const glm::vec3& position = vertices[i].Position;
            out.Rest.Min = glm::min(out.Rest.Min, position);
            out.Rest.Max = glm::max(out.Rest.Max, position);
            for (u32 lane = 0; lane < 4; ++lane)
            {
                const u32 bone = influences[i].m_BoneIDs[lane];
                if (bone >= boneCount || !(influences[i].m_Weights[lane] > 0.0f))
                    continue;
                auto& box = out.Bones[static_cast<i32>(bone)];
                box.Min = glm::min(box.Min, position);
                box.Max = glm::max(box.Max, position);
            }
        }
        return true;
    }
} // namespace OloEngine
