#include "OloEnginePCH.h"
#include "MeshSource.h"
#include "OloEngine/Renderer/MeshOptimization.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/VertexArray.h"
#include "OloEngine/Renderer/VertexBuffer.h"
#include "OloEngine/Renderer/IndexBuffer.h"
#include "OloEngine/Task/ParallelFor.h"
#include "OloEngine/Debug/Instrumentor.h"
#include "OloEngine/Renderer/Debug/RendererMemoryReport.h"

namespace OloEngine
{
    // Context structs for ParallelForWithTaskContext - must be in OloEngine namespace for ADL
    struct FBoundsContext
    {
        glm::vec3 Min{ std::numeric_limits<f32>::max() };
        glm::vec3 Max{ std::numeric_limits<f32>::lowest() };
    };

    struct FRadiusContext
    {
        f32 MaxRadius = 0.0f;
    };

    MeshSource::MeshSource(const TArray<Vertex>& vertices, const TArray<u32>& indices)
        // Copy the inputs into temporaries and delegate to the move constructor.
        //
        // Do NOT copy-initialise m_Vertices/m_Indices directly here. Doing so
        // corrupted the heap: under an optimised (Release/LTO) build, copy-
        // constructing these TArray members in place inside a heap-allocated
        // MeshSource (the Ref<MeshSource>::Create path) overran the object and
        // clobbered adjacent heap allocations. The fault was invisible on the
        // stack (slack absorbed the overrun) and to ASan (the engine's custom
        // FMemory allocator is not instrumented), so it only surfaced as an
        // intermittent access violation in a later, unrelated allocation — e.g.
        // the MeshBVHQuery.BuildsFromMeshSourceOverload cross-vendor crash.
        // Copy-then-move routes construction through the move constructor below,
        // which is unaffected, and removes the duplicated init logic.
        : MeshSource(TArray<Vertex>(vertices), TArray<u32>(indices))
    {
    }

    MeshSource::MeshSource(TArray<Vertex>&& vertices, TArray<u32>&& indices)
        : m_Vertices(MoveTemp(vertices)), m_Indices(MoveTemp(indices))
    {
        // Initialize bone influences with same size as vertices (all zeroed)
        m_BoneInfluences.SetNum(m_Vertices.Num());
        CalculateBounds();
    }

    MeshSource::MeshSource(const std::vector<Vertex>& vertices, const std::vector<u32>& indices)
    {
        // Convert std::vector to TArray
        m_Vertices.Reserve(static_cast<i32>(vertices.size()));
        m_Vertices.Append(vertices.data(), static_cast<i32>(vertices.size()));
        m_Indices.Reserve(static_cast<i32>(indices.size()));
        m_Indices.Append(indices.data(), static_cast<i32>(indices.size()));
        // Initialize bone influences with same size as vertices (all zeroed)
        m_BoneInfluences.SetNum(m_Vertices.Num());
        CalculateBounds();
    }

    MeshSource::MeshSource(std::vector<Vertex>&& vertices, std::vector<u32>&& indices)
    {
        // Convert std::vector to TArray (move data)
        m_Vertices.Reserve(static_cast<i32>(vertices.size()));
        for (auto& v : vertices)
        {
            m_Vertices.Add(std::move(v));
        }
        m_Indices.Reserve(static_cast<i32>(indices.size()));
        m_Indices.Append(indices.data(), static_cast<i32>(indices.size()));
        // Initialize bone influences with same size as vertices (all zeroed)
        m_BoneInfluences.SetNum(m_Vertices.Num());
        CalculateBounds();
    }

    void MeshSource::Build()
    {
        OLO_PROFILE_FUNCTION();

        if (m_Built)
            return;
        // Built lazily, often inside a pass: attribute the geometry to the mesh, not the pass.
        const RendererMemoryOwnerScope memoryOwner("MeshSource", MemoryLifetime::Asset);

        // ADR 0011 amendment (86): with no graphics device (OloServer, headless
        // asset use) every Create/Bind below calls through null loader pointers.
        // The CPU-side data (vertices, indices, bounds) is already complete and
        // stays usable; skip only the GPU build, without latching m_Built, so a
        // later call on a device-carrying process still uploads.
        if (!RenderCommand::IsDeviceAvailable())
        {
            static bool s_WarnedNoDevice = false;
            if (!s_WarnedNoDevice)
            {
                s_WarnedNoDevice = true;
                OLO_CORE_WARN("MeshSource::Build: no graphics device available — keeping CPU data, "
                              "deferring GPU buffer creation");
            }
            return;
        }

        // Nothing below creates a vertex or index buffer for an empty array, and then binds
        // it unconditionally: a mesh with no triangles (an importer that dropped every face,
        // issue #1440) dereferenced a null IndexBuffer here. Refuse it, without latching
        // m_Built, and name the mesh.
        if (m_Vertices.IsEmpty() || m_Indices.IsEmpty())
        {
            OLO_CORE_ERROR("MeshSource::Build: '{}' has {} vertices and {} indices — nothing to upload, "
                           "the mesh is left unbuilt",
                           m_Submeshes.IsEmpty() ? "<unnamed>" : *m_Submeshes[0].m_NodeName, m_Vertices.Num(),
                           m_Indices.Num());
            return;
        }

        // Optimize mesh data before GPU upload (vertex cache, overdraw, fetch)
        // Skip if data was already optimized (e.g., loaded from binary cache)
        // A stream OptimizeMesh refuses is not a triangle list over the vertex array;
        // uploading it would draw garbage or read past the vertex buffer (#1440).
        if (!m_PreOptimized && !MeshOptimization::OptimizeMesh(*this))
        {
            OLO_CORE_ERROR("MeshSource::Build: '{}' has a malformed index stream — the mesh is left unbuilt",
                           m_Submeshes.IsEmpty() ? "<unnamed>" : *m_Submeshes[0].m_NodeName);
            return;
        }

        // Ensure bounds are calculated before building GPU resources
        CalculateBounds();
        CalculateSubmeshBounds();

        BuildVertexBuffer();
        BuildIndexBuffer();

        // Build bone influence buffer if we have rigged data
        if (HasSkeleton() && !m_BoneInfluences.IsEmpty())
        {
            BuildBoneInfluenceBuffer();
        }

        // Lightmap UV stream (issue #439) — static meshes only. Attribute indices are
        // assigned by AddVertexBuffer order, so gating on !HasSkeleton() pins
        // a_TexCoord2 at location 3 for every mesh that has the stream, and keeps
        // bone IDs/weights at 3/4 for every skinned mesh (which never gets one —
        // skinned geometry is dynamic and samples probes instead of lightmaps).
        if (!HasSkeleton() && HasLightmapUVs())
        {
            BuildLightmapUVBuffer();
        }
        else
        {
            m_LightmapUVBuffer = nullptr;
        }

        m_VertexArray = VertexArray::Create();
        m_VertexArray->Bind();

        m_VertexBuffer->Bind();
        m_VertexArray->AddVertexBuffer(m_VertexBuffer);

        // Add bone influence buffer as second vertex buffer if available
        if (m_BoneInfluenceBuffer)
        {
            m_BoneInfluenceBuffer->Bind();
            m_VertexArray->AddVertexBuffer(m_BoneInfluenceBuffer);
        }

        // Lightmap UV stream rides after the base stream: a_TexCoord2 at location 3
        if (m_LightmapUVBuffer)
        {
            m_LightmapUVBuffer->Bind();
            m_VertexArray->AddVertexBuffer(m_LightmapUVBuffer);
            m_LightmapUVStubBuffer = nullptr;
        }
        else if (!HasSkeleton())
        {
            // Static mesh with no UV2 stream: back location 3 with an 8-byte
            // stride-0 constant buffer instead of leaving the attribute
            // disabled. Both the forward PBR program and the
            // deferred G-Buffer program (issue #865) read a_TexCoord2
            // unconditionally, and drawing it with the attribute enabled on
            // one mesh and disabled on the next makes NVIDIA specialize a
            // vertex-shader variant per attribute-layout permutation (GL
            // debug id 131218, the "recompiled based on GL state"
            // warning + stack capture at the draw site). The value is never
            // consumed — InstanceData's all-zero LightmapScaleOffset gates
            // sampling — only the layout parity matters. Skinned meshes are
            // untouched: locations 3/4 are their bone streams, present on
            // every skinned VAO alike.
            if (!m_LightmapUVStubBuffer)
            {
                constexpr f32 kZeroUV2[2] = { 0.0f, 0.0f };
                m_LightmapUVStubBuffer = VertexBuffer::Create(static_cast<const void*>(kZeroUV2), sizeof(kZeroUV2));
                m_LightmapUVStubBuffer->SetLayout({ { ShaderDataType::Float2, "a_TexCoord2" } });
            }
            m_VertexArray->AddConstantVertexBuffer(m_LightmapUVStubBuffer);
        }

        m_IndexBuffer->Bind();
        m_VertexArray->SetIndexBuffer(m_IndexBuffer);

        m_VertexArray->Unbind();

        // Build shadow index buffer + VAO if shadow indices were generated
        if (HasShadowIndices())
        {
            BuildShadowIndexBuffer();
        }
        else
        {
            // Clear stale GPU resources if shadow indices were removed (e.g. by re-optimization)
            m_ShadowVertexArray = nullptr;
            m_ShadowIndexBuffer = nullptr;
        }

        m_Built = true;
        ++m_Generation;
    }

    void MeshSource::BuildVertexBuffer()
    {
        if (m_Vertices.IsEmpty())
            return;

        m_VertexBuffer = VertexBuffer::Create(static_cast<const void*>(m_Vertices.GetData()),
                                              static_cast<u32>(m_Vertices.Num() * sizeof(Vertex)));
        m_VertexBuffer->SetLayout(Vertex::GetLayout());
    }

    void MeshSource::BuildIndexBuffer()
    {
        if (m_Indices.IsEmpty())
            return;

        m_IndexBuffer = IndexBuffer::Create(m_Indices.GetData(),
                                            static_cast<u32>(m_Indices.Num()));
    }

    void MeshSource::BuildLightmapUVBuffer()
    {
        if (m_LightmapUVs.IsEmpty())
            return;

        BufferLayout lightmapUVLayout = {
            { ShaderDataType::Float2, "a_TexCoord2" }
        };

        m_LightmapUVBuffer = VertexBuffer::Create(static_cast<const void*>(m_LightmapUVs.GetData()),
                                                  static_cast<u32>(m_LightmapUVs.Num() * sizeof(glm::vec2)));
        m_LightmapUVBuffer->SetLayout(lightmapUVLayout);
    }

    void MeshSource::BuildShadowIndexBuffer()
    {
        OLO_PROFILE_FUNCTION();

        if (m_ShadowIndices.IsEmpty() || !m_VertexBuffer)
        {
            // Clear any previously created GPU state so stale resources aren't left bound
            m_ShadowIndexBuffer = nullptr;
            m_ShadowVertexArray = nullptr;
            return;
        }

        m_ShadowIndexBuffer = IndexBuffer::Create(m_ShadowIndices.GetData(),
                                                  static_cast<u32>(m_ShadowIndices.Num()));

        m_ShadowVertexArray = VertexArray::Create();
        m_ShadowVertexArray->Bind();

        m_VertexBuffer->Bind();
        m_ShadowVertexArray->AddVertexBuffer(m_VertexBuffer);

        if (m_BoneInfluenceBuffer)
        {
            m_BoneInfluenceBuffer->Bind();
            m_ShadowVertexArray->AddVertexBuffer(m_BoneInfluenceBuffer);
        }

        m_ShadowIndexBuffer->Bind();
        m_ShadowVertexArray->SetIndexBuffer(m_ShadowIndexBuffer);

        m_ShadowVertexArray->Unbind();
    }

    void MeshSource::BuildBoneInfluenceBuffer()
    {
        if (m_BoneInfluences.IsEmpty())
            return;

        // Create buffer layout for bone influences
        BufferLayout boneInfluenceLayout = {
            { ShaderDataType::Int4, "a_BoneIDs" },      // 4 bone IDs
            { ShaderDataType::Float4, "a_BoneWeights" } // 4 bone weights
        };

        m_BoneInfluenceBuffer = VertexBuffer::Create(static_cast<const void*>(m_BoneInfluences.GetData()),
                                                     static_cast<u32>(m_BoneInfluences.Num() * sizeof(BoneInfluence)));
        m_BoneInfluenceBuffer->SetLayout(boneInfluenceLayout);
    }

    void MeshSource::CalculateBounds()
    {
        if (m_Vertices.IsEmpty())
        {
            m_BoundingBox = BoundingBox();
            m_BoundingSphere = BoundingSphere();
            return;
        }

        const i32 vertexCount = m_Vertices.Num();

        // Threshold for parallel processing - small meshes aren't worth the overhead
        constexpr i32 PARALLEL_THRESHOLD = 1024;

        glm::vec3 min, max;

        if (vertexCount >= PARALLEL_THRESHOLD)
        {
            // Use parallel reduction for large meshes
            TArray<FBoundsContext> contexts;
            ParallelForWithTaskContext(
                "MeshSource::CalculateBounds",
                contexts,
                vertexCount,
                256, // MinBatchSize
                [this](FBoundsContext& ctx, i32 index)
                {
                    const glm::vec3& pos = m_Vertices[index].Position;
                    ctx.Min = glm::min(ctx.Min, pos);
                    ctx.Max = glm::max(ctx.Max, pos);
                });

            // Reduce contexts to get final min/max
            min = glm::vec3(std::numeric_limits<f32>::max());
            max = glm::vec3(std::numeric_limits<f32>::lowest());
            for (const auto& ctx : contexts)
            {
                min = glm::min(min, ctx.Min);
                max = glm::max(max, ctx.Max);
            }
        }
        else
        {
            // Sequential for small meshes
            min = m_Vertices[0].Position;
            max = m_Vertices[0].Position;
            for (const auto& vertex : m_Vertices)
            {
                min = glm::min(min, vertex.Position);
                max = glm::max(max, vertex.Position);
            }
        }

        // For animated meshes, expand bounds to account for bone transformations
        if (HasBoneInfluences())
        {
            // Calculate the size of the bounding box
            glm::vec3 size = max - min;
            f32 maxDimension = glm::max(glm::max(size.x, size.y), size.z);

            // Expand by a large percentage for skeletal animation (200% to handle extended limbs)
            f32 expansionFactor = maxDimension * 2.0f;

            // Also ensure a substantial minimum expansion for small models
            expansionFactor = glm::max(expansionFactor, 0.5f);

            min -= glm::vec3(expansionFactor);
            max += glm::vec3(expansionFactor);
        }

        m_BoundingBox = BoundingBox(min, max);

        glm::vec3 center = (min + max) * 0.5f;
        f32 radius = 0.0f;

        if (vertexCount >= PARALLEL_THRESHOLD)
        {
            // Parallel radius calculation
            TArray<FRadiusContext> radiusContexts;
            ParallelForWithTaskContext(
                "MeshSource::CalculateSphereRadius",
                radiusContexts,
                vertexCount,
                256, // MinBatchSize
                [this, center](FRadiusContext& ctx, i32 index)
                {
                    f32 distance = glm::length(m_Vertices[index].Position - center);
                    ctx.MaxRadius = glm::max(ctx.MaxRadius, distance);
                });

            // Reduce to find max radius
            for (const auto& ctx : radiusContexts)
            {
                radius = glm::max(radius, ctx.MaxRadius);
            }
        }
        else
        {
            // Sequential for small meshes
            for (const auto& vertex : m_Vertices)
            {
                f32 distance = glm::length(vertex.Position - center);
                radius = glm::max(radius, distance);
            }
        }

        // For animated meshes, also expand the bounding sphere radius
        if (HasBoneInfluences())
        {
            radius *= 1.5f; // 50% expansion for animated models
        }

        m_BoundingSphere = BoundingSphere(center, radius);
    }

    void MeshSource::CalculateSubmeshBounds()
    {
        const bool hasBoneInfluences = HasBoneInfluences();
        for (auto& submesh : m_Submeshes)
        {
            if (submesh.m_VertexCount == 0 || submesh.m_BaseVertex >= static_cast<u32>(m_Vertices.Num()))
            {
                submesh.m_BoundingBox = BoundingBox();
                continue;
            }

            // Calculate bounds for this specific submesh
            u32 startVertex = submesh.m_BaseVertex;
            u32 endVertex = std::min(startVertex + submesh.m_VertexCount, static_cast<u32>(m_Vertices.Num()));

            if (startVertex >= endVertex)
            {
                submesh.m_BoundingBox = BoundingBox();
                continue;
            }

            glm::vec3 min = m_Vertices[startVertex].Position;
            glm::vec3 max = m_Vertices[startVertex].Position;

            for (u32 i = startVertex; i < endVertex; ++i)
            {
                min = glm::min(min, m_Vertices[i].Position);
                max = glm::max(max, m_Vertices[i].Position);
            }

            // For animated meshes, expand submesh bounds to account for bone transformations
            if (hasBoneInfluences)
            {
                // Calculate the size of the submesh bounding box
                glm::vec3 size = max - min;
                f32 maxDimension = glm::max(glm::max(size.x, size.y), size.z);

                // Expand by a large percentage for skeletal animation (200% to handle extended limbs)
                f32 expansionFactor = maxDimension * 2.0f;

                // Also ensure a substantial minimum expansion for small submeshes
                expansionFactor = glm::max(expansionFactor, 0.5f);

                min -= glm::vec3(expansionFactor);
                max += glm::vec3(expansionFactor);
            }

            submesh.m_BoundingBox = BoundingBox(min, max);
        }
    }
    void MeshSource::NoteMorphWrite()
    {
        // Counted before the bounds: a write whose positions are all
        // non-finite still replaced what the source held.
        ++m_MorphWriteRevision;
        bool any = m_MorphWritten;
        glm::vec3 min = m_MorphWrittenBounds.Min;
        glm::vec3 max = m_MorphWrittenBounds.Max;
        for (const Vertex& vertex : m_Vertices)
        {
            const glm::vec3& p = vertex.Position;
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
                continue;
            min = any ? glm::min(min, p) : p;
            max = any ? glm::max(max, p) : p;
            any = true;
        }
        if (!any)
            return;
        m_MorphWrittenBounds = BoundingBox(min, max);
        m_MorphWritten = true;
    }

    Ref<MeshSource> MeshSource::CreateDeformedOverlay(const Ref<MeshSource>& base)
    {
        if (!base)
        {
            return nullptr;
        }

        auto overlay = Ref<MeshSource>::Create();
        overlay->m_Vertices = base->m_Vertices;
        overlay->m_Indices = base->m_Indices;
        overlay->m_Submeshes = base->m_Submeshes;
        overlay->m_Materials = base->m_Materials;
        overlay->m_ImportSettings = base->m_ImportSettings;
        overlay->m_ImportedMaterials = base->m_ImportedMaterials;
        overlay->m_Skeleton = base->m_Skeleton;
        overlay->m_BoneInfo = base->m_BoneInfo;
        overlay->m_BoneInfluences = base->m_BoneInfluences;
        overlay->m_MorphTargets = base->m_MorphTargets;
        overlay->m_LightmapUVs = base->m_LightmapUVs;
        overlay->m_ShadowIndices = base->m_ShadowIndices;
        overlay->m_BoundingBox = base->m_BoundingBox;
        overlay->m_BoundingSphere = base->m_BoundingSphere;
        overlay->m_PreOptimized = base->m_PreOptimized;
        overlay->m_SourceIsRigged = base->m_SourceIsRigged;

        // Per-entity morph state starts clean; never inherit a write record.
        overlay->m_MorphWritten = false;
        overlay->m_MorphWrittenBounds = BoundingBox();
        overlay->m_MorphWriteRevision = 0;

        // Only create GPU resources when `base` actually built them (headless
        // tests and OloServer have no graphics device).
        if (base->HasVertexBuffer() && base->m_IndexBuffer)
        {
            overlay->BuildVertexBuffer();

            // Share immutable GPU streams with the base source.
            overlay->m_IndexBuffer = base->m_IndexBuffer;
            overlay->m_BoneInfluenceBuffer = base->m_BoneInfluenceBuffer;
            overlay->m_LightmapUVBuffer = base->m_LightmapUVBuffer;
            overlay->m_LightmapUVStubBuffer = base->m_LightmapUVStubBuffer;
            overlay->m_ShadowIndexBuffer = base->m_ShadowIndexBuffer;

            // Mirror MeshSource::Build()'s attribute layout so shaders see
            // identical vertex-input bindings.
            overlay->m_VertexArray = VertexArray::Create();
            overlay->m_VertexArray->Bind();

            overlay->m_VertexBuffer->Bind();
            overlay->m_VertexArray->AddVertexBuffer(overlay->m_VertexBuffer);

            if (overlay->m_BoneInfluenceBuffer)
            {
                overlay->m_BoneInfluenceBuffer->Bind();
                overlay->m_VertexArray->AddVertexBuffer(overlay->m_BoneInfluenceBuffer);
            }

            if (overlay->m_LightmapUVBuffer)
            {
                overlay->m_LightmapUVBuffer->Bind();
                overlay->m_VertexArray->AddVertexBuffer(overlay->m_LightmapUVBuffer);
            }
            else if (!overlay->HasSkeleton() && overlay->m_LightmapUVStubBuffer)
            {
                overlay->m_VertexArray->AddConstantVertexBuffer(overlay->m_LightmapUVStubBuffer);
            }

            overlay->m_IndexBuffer->Bind();
            overlay->m_VertexArray->SetIndexBuffer(overlay->m_IndexBuffer);
            overlay->m_VertexArray->Unbind();

            if (base->m_ShadowVertexArray && overlay->m_ShadowIndexBuffer)
            {
                overlay->m_ShadowVertexArray = VertexArray::Create();
                overlay->m_ShadowVertexArray->Bind();

                overlay->m_VertexBuffer->Bind();
                overlay->m_ShadowVertexArray->AddVertexBuffer(overlay->m_VertexBuffer);

                if (overlay->m_BoneInfluenceBuffer)
                {
                    overlay->m_BoneInfluenceBuffer->Bind();
                    overlay->m_ShadowVertexArray->AddVertexBuffer(overlay->m_BoneInfluenceBuffer);
                }

                overlay->m_ShadowIndexBuffer->Bind();
                overlay->m_ShadowVertexArray->SetIndexBuffer(overlay->m_ShadowIndexBuffer);
                overlay->m_ShadowVertexArray->Unbind();
            }

            overlay->m_Built = base->m_Built;
            overlay->m_Generation = base->m_Generation;
        }

        return overlay;
    }

    BoundingBox MeshSource::GetMorphedSubmeshBounds(const u32 index) const
    {
        const BoundingBox stored =
            index < static_cast<u32>(m_Submeshes.Num()) ? m_Submeshes[index].m_BoundingBox : GetBoundingBox();
        if (!m_MorphWritten)
            return stored;
        return BoundingBox(glm::min(stored.Min, m_MorphWrittenBounds.Min), glm::max(stored.Max, m_MorphWrittenBounds.Max));
    }
} // namespace OloEngine
