#pragma once

#include <span>

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/Vertex.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/MeshImportSettings.h"
#include "OloEngine/Renderer/BoundingVolume.h"
#include "OloEngine/Animation/Skeleton.h"
#include "OloEngine/Animation/MorphTargets/MorphTargetSet.h"
#include "OloEngine/Asset/Asset.h"
#include "OloEngine/Renderer/VertexBuffer.h"
#include "OloEngine/Renderer/VertexArray.h"
#include "OloEngine/Renderer/IndexBuffer.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Containers/Map.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <memory>
#include <stdexcept>
#include <string>
#include <limits>
#include <optional>
#include <vector>

namespace OloEngine
{
    // @brief Submesh data structure for organizing mesh geometry
    // Compatible with Hazel's Submesh class for asset compatibility
    struct Submesh
    {
        // Large fixed-size members first (64 bytes each)
        glm::mat4 m_Transform{ 1.0f }; // World transform
        glm::mat4 m_LocalTransform{ 1.0f };
        BoundingBox m_BoundingBox;

        // Group all u32 fields together (4 bytes each)
        u32 m_BaseVertex = 0;
        u32 m_BaseIndex = 0;
        u32 m_MaterialIndex = 0;
        u32 m_IndexCount = 0;
        u32 m_VertexCount = 0;

        // Variable-sized members and bool at the end.
        //
        // FString, not std::string: Submesh lives in a TArray, which relocates
        // its elements bitwise (see Containers/String.h). libstdc++'s
        // std::string points into its own SSO buffer and does not survive that
        // — it aborted with "free(): invalid pointer" in ~TArray<Submesh>.
        FString m_NodeName, m_MeshName;
        bool m_IsRigged = false;

        // Static assertions to verify expected size optimization
        static_assert(sizeof(glm::mat4) == 64, "Expected glm::mat4 to be 64 bytes");
        static_assert(sizeof(glm::vec3) == 12, "Expected glm::vec3 to be 12 bytes");
        static_assert(alignof(glm::mat4) == 4, "Expected glm::mat4 alignment of 4 bytes");
        static_assert(alignof(BoundingBox) <= 4, "Expected BoundingBox alignment <= 4 bytes");
        // BoundingBox contains 2 glm::vec3, so should be 24 bytes
        // Total fixed-size data: 64 + 64 + 24 + 20 = 172 bytes (before alignment)
        // With proper member ordering, padding should be minimal
    };

    // @brief Bone info structure for mapping mesh vertices to skeleton bones
    // Similar to Hazel's BoneInfo but adapted for OloEngine's architecture
    struct BoneInfo
    {
        glm::mat4 m_InverseBindPose; // Inverse bind pose matrix for skinning
        u32 m_BoneIndex;             // Index into the skeleton

        BoneInfo() : m_InverseBindPose(1.0f), m_BoneIndex(std::numeric_limits<u32>::max()) {}
        BoneInfo(const glm::mat4& inverseBindPose, u32 boneIndex)
            : m_InverseBindPose(inverseBindPose), m_BoneIndex(boneIndex) {}
    };

    // @brief Bone influence structure for vertex skinning data (Hazel-style)
    // This stores bone IDs and weights separately from vertex data
    struct BoneInfluence
    {
        u32 m_BoneIDs[4] = { 0, 0, 0, 0 };             // Up to 4 bone IDs affecting this vertex
        f32 m_Weights[4] = { 0.0f, 0.0f, 0.0f, 0.0f }; // Corresponding weights (should sum to 1.0)

        BoneInfluence() = default;
        BoneInfluence(const glm::ivec4& boneIds, const glm::vec4& weights)
        {
            for (int i = 0; i < 4; ++i)
            {
                m_BoneIDs[i] = boneIds[i];
                m_Weights[i] = weights[i];
            }
        }

        // Helper methods for easier access
        void SetBoneData(u32 index, u32 boneId, f32 weight)
        {
            if (index >= 4)
            {
                OLO_CORE_ERROR("SetBoneData: index out of bounds (index: {}, max: 3)", index);
                return;
            }

            m_BoneIDs[index] = boneId;
            m_Weights[index] = weight;
        }

        void Normalize()
        {
            f32 totalWeight = m_Weights[0] + m_Weights[1] + m_Weights[2] + m_Weights[3];
            if (totalWeight > 0.0f)
            {
                for (int i = 0; i < 4; ++i)
                    m_Weights[i] /= totalWeight;
            }
        }
    };

    // @brief Unified mesh source that can handle both static and animated meshes
    //
    // This class replaces the previous separate Mesh/animated mesh distinction with a unified
    // approach similar to Hazel's MeshSource. It can contain skeleton data for
    // animated meshes but also works perfectly for static meshes.
    class MeshSource : public Asset
    {
      public:
        MeshSource() = default;
        MeshSource(const TArray<Vertex>& vertices, const TArray<u32>& indices);
        MeshSource(TArray<Vertex>&& vertices, TArray<u32>&& indices);
        // Overloads for std::vector compatibility
        MeshSource(const std::vector<Vertex>& vertices, const std::vector<u32>& indices);
        MeshSource(std::vector<Vertex>&& vertices, std::vector<u32>&& indices);
        virtual ~MeshSource() = default;

        // Core mesh data accessors
        const TArray<Vertex>& GetVertices() const
        {
            return m_Vertices;
        }
        const TArray<u32>& GetIndices() const
        {
            return m_Indices;
        }
        const TArray<Submesh>& GetSubmeshes() const
        {
            return m_Submeshes;
        }

        TArray<Vertex>& GetVertices()
        {
            return m_Vertices;
        }
        TArray<u32>& GetIndices()
        {
            return m_Indices;
        }
        TArray<Submesh>& GetSubmeshes()
        {
            return m_Submeshes;
        }

        // Submesh management
        void AddSubmesh(const Submesh& submesh)
        {
            m_Submeshes.Add(submesh);
            m_Built = false;
            CalculateSubmeshBounds();
            CalculateBounds();
        }
        void SetSubmeshes(const TArray<Submesh>& submeshes)
        {
            m_Submeshes = submeshes;

            // Prune material entries whose keys reference submesh indices that are now out of range
            TArray<u32> keysToRemove;
            for (const auto& [key, value] : m_Materials)
            {
                if (key >= static_cast<u32>(submeshes.Num()))
                    keysToRemove.Add(key);
            }
            for (u32 key : keysToRemove)
                m_Materials.Remove(key);

            m_Built = false;
            CalculateSubmeshBounds();
            CalculateBounds();
        }

        // Materials imported from the source file, indexed by Submesh::m_MaterialIndex.
        //
        // Distinct from m_Materials below, which maps a submesh index to a *MaterialAsset
        // handle* and is only ever populated on the asset-pack path. Nothing populated it
        // on the editor path, so a MeshSource asset carried no materials at all and every
        // consumer that resolves materials through the MeshSource (MeshComponent,
        // VirtualMeshComponent) rendered with the flat engine-default material. Model has
        // always had the real Ref<Material> objects; this just carries them across so a
        // MeshSource asset is self-sufficient.
        [[nodiscard]] std::span<const Ref<Material>> GetImportedMaterials() const
        {
            return { m_ImportedMaterials.GetData(), static_cast<sizet>(m_ImportedMaterials.Num()) };
        }
        void SetImportedMaterials(TArray<Ref<Material>> materials)
        {
            m_ImportedMaterials = std::move(materials);
        }
        template<typename Allocator>
        void SetImportedMaterials(const std::vector<Ref<Material>, Allocator>& materials)
        {
            m_ImportedMaterials.Reset();
            m_ImportedMaterials.Append(materials);
        }
        // Material for a submesh, or nullptr when the mesh carries none / the index is out
        // of range. Callers fall back to their own default.
        [[nodiscard]] Ref<Material> GetImportedMaterialForSubmesh(u32 submeshIndex) const
        {
            if (submeshIndex >= static_cast<u32>(m_Submeshes.Num()))
            {
                return nullptr;
            }
            u32 const materialIndex = m_Submeshes[static_cast<i32>(submeshIndex)].m_MaterialIndex;
            if (materialIndex >= static_cast<u32>(m_ImportedMaterials.Num()))
            {
                return nullptr;
            }
            return m_ImportedMaterials[materialIndex];
        }

        // Non-owning observer into m_ImportedMaterials for a submesh (or nullptr — same fall-through
        // as GetImportedMaterialForSubmesh). The pointer is valid for as long as THIS MeshSource
        // lives. Read-only callers (SubmeshMaterialResolve) use this instead of the Ref-returning
        // overload so they never materialise a local owning Ref whose destruction would leave a
        // returned reference dangling (SonarQube "use of memory after it is freed").
        [[nodiscard]] const Material* GetImportedMaterialPtrForSubmesh(u32 submeshIndex) const
        {
            if (submeshIndex >= static_cast<u32>(m_Submeshes.Num()))
            {
                return nullptr;
            }
            u32 const materialIndex = m_Submeshes[static_cast<i32>(submeshIndex)].m_MaterialIndex;
            if (materialIndex >= static_cast<u32>(m_ImportedMaterials.Num()))
            {
                return nullptr;
            }
            return m_ImportedMaterials[materialIndex].get();
        }

        // Material management
        const TMap<u32, AssetHandle>& GetMaterials() const
        {
            return m_Materials;
        }
        void SetMaterial(u32 index, AssetHandle material)
        {
            // Validate material handle (UUID 0 is invalid)
            if (static_cast<u64>(material) == 0)
            {
                OLO_CORE_ERROR("SetMaterial: invalid material handle (null UUID) for index {}", index);
                return;
            }

            // Validate index bounds (reasonable range for material indices)
            if (constexpr u32 MAX_MATERIAL_INDEX = 65535; index > MAX_MATERIAL_INDEX) // Reasonable upper limit
            {
                OLO_CORE_ERROR("SetMaterial: material index {} exceeds maximum allowed ({})", index, MAX_MATERIAL_INDEX);
                return;
            }

            m_Materials.Add(index, material);
            m_Built = false;
        }
        bool HasMaterial(u32 index) const
        {
            return m_Materials.Contains(index);
        }

        // Additional material management with proper state invalidation
        void RemoveMaterial(u32 index)
        {
            if (m_Materials.Contains(index))
            {
                m_Materials.Remove(index);
                m_Built = false; // Invalidate GPU state
            }
        }

        void ClearMaterials()
        {
            if (!m_Materials.IsEmpty())
            {
                m_Materials.Empty();
                m_Built = false; // Invalidate GPU state
            }
        }
        std::optional<AssetHandle> GetMaterial(u32 index) const
        {
            const AssetHandle* found = m_Materials.Find(index);
            return found ? std::optional<AssetHandle>(*found) : std::nullopt;
        }

        // Skeleton and rigging
        bool HasSkeleton() const
        {
            return m_Skeleton != nullptr;
        }
        const Skeleton* GetSkeleton() const
        {
            return m_Skeleton.get();
        }
        Skeleton* GetSkeleton()
        {
            return m_Skeleton.get();
        }
        // The vertex array's layout depends on it: a skinned one carries the
        // bone stream at locations 3/4, a static one the UV2 stub at 3. So a
        // skeleton attached after the first Build invalidates it, as a material
        // change does, and the next Build lays the array out for skinning.
        // Without that, a source built static and rigged afterwards drew on GL
        // with no bone stream (every vertex collapsed), while Vulkan, which
        // does not read these attributes, drew it posed.
        void SetSkeleton(Ref<Skeleton> skeleton)
        {
            if (m_Skeleton != skeleton)
            {
                m_Skeleton = std::move(skeleton);
                m_Built = false;
            }
        }
        // The owning reference, for a derived source (an LOD level) that must share
        // the SAME skeleton as the mesh it was simplified from. GetSkeleton() hands
        // back a raw pointer, which cannot express that shared ownership.
        const Ref<Skeleton>& GetSkeletonRef() const
        {
            return m_Skeleton;
        }

        bool IsSubmeshRigged(u32 submeshIndex) const
        {
            if (submeshIndex >= static_cast<u32>(m_Submeshes.Num()))
            {
                OLO_CORE_ERROR("IsSubmeshRigged: submesh index {} out of range (size: {})", submeshIndex, m_Submeshes.Num());
                throw std::out_of_range("Submesh index out of range");
            }
            return m_Submeshes[submeshIndex].m_IsRigged;
        }

        // Bone information for skinning
        const TArray<BoneInfo>& GetBoneInfo() const
        {
            return m_BoneInfo;
        }
        TArray<BoneInfo>& GetBoneInfo()
        {
            return m_BoneInfo;
        }

        const BoneInfo& GetBoneInfo(u32 index) const
        {
            if (index >= static_cast<u32>(m_BoneInfo.Num()))
            {
                OLO_CORE_ERROR("Bone info index {} out of range (size: {})", index, m_BoneInfo.Num());
                throw std::out_of_range("Bone info index out of range");
            }
            return m_BoneInfo[index];
        }

        // Bone influences for vertices (Hazel-style: one per vertex, separate from vertex data)
        const TArray<BoneInfluence>& GetBoneInfluences() const
        {
            return m_BoneInfluences;
        }
        TArray<BoneInfluence>& GetBoneInfluences()
        {
            return m_BoneInfluences;
        }

        // Lightmap UV channel (issue #439). A SEPARATE per-vertex stream, deliberately
        // not a Vertex member: only lightmapped static meshes pay for it, and the
        // 32-byte Vertex contract (with every Vulkan vertex-pull stride mirroring it)
        // stays untouched. Parallel to m_Vertices — one vec2 per vertex, remapped by
        // MeshOptimization alongside bone influences. Empty = no lightmap
        // parameterization; LightmapUnwrap generates one at bake time.
        const TArray<glm::vec2>& GetLightmapUVs() const
        {
            return m_LightmapUVs;
        }
        TArray<glm::vec2>& GetLightmapUVs()
        {
            return m_LightmapUVs;
        }
        void SetLightmapUVs(TArray<glm::vec2>&& lightmapUVs)
        {
            m_LightmapUVs = MoveTemp(lightmapUVs);
        }
        // True only when the stream is complete: a partial stream (count mismatch after
        // an external edit) is treated as absent rather than sampled out of range.
        bool HasLightmapUVs() const
        {
            return !m_LightmapUVs.IsEmpty() && m_LightmapUVs.Num() == m_Vertices.Num();
        }

        // Add bone influence for a specific vertex
        void SetVertexBoneData(u32 vertexIndex, const BoneInfluence& influence)
        {
            if (vertexIndex >= static_cast<u32>(m_BoneInfluences.Num()))
            {
                OLO_CORE_ERROR("SetVertexBoneData: vertex index out of bounds (index: {}, size: {})", vertexIndex, m_BoneInfluences.Num());
                throw std::out_of_range("Vertex index out of range");
            }
            m_BoneInfluences[vertexIndex] = influence;
        }

        // Get bone influence for a specific vertex
        const BoneInfluence& GetVertexBoneData(u32 vertexIndex) const
        {
            if (vertexIndex >= static_cast<u32>(m_BoneInfluences.Num()))
            {
                OLO_CORE_ERROR("GetVertexBoneData: vertex index out of bounds (index: {}, size: {})", vertexIndex, m_BoneInfluences.Num());
                throw std::out_of_range("Vertex index out of range");
            }
            return m_BoneInfluences[vertexIndex];
        }

        // Check if this mesh has bone influences for animation
        bool HasBoneInfluences() const
        {
            // Constructors pre-allocate m_BoneInfluences to vertices.Num() so callers
            // can later SetVertexBoneData(index, ...). A non-empty array therefore says
            // nothing about whether real skinning data is present — for a static mesh
            // every entry is default-constructed with all-zero weights. Detect real
            // influence by finding at least one non-zero weight; static meshes report
            // false, animated meshes report true. Bounds calculation relies on this
            // to skip the 200% expansion intended for skeletal extension.
            // Bone weights are non-negative (they're a convex combination), so any
            // weight > 0 means real bone data was set. Default-constructed entries
            // have all weights at exactly 0.
            for (i32 i = 0, n = m_BoneInfluences.Num(); i < n; ++i)
            {
                const auto& w = m_BoneInfluences[i].m_Weights;
                if (w[0] > 0.0f || w[1] > 0.0f || w[2] > 0.0f || w[3] > 0.0f)
                    return true;
            }
            return false;
        }

        // Utility methods
        void CalculateBounds();
        void CalculateSubmeshBounds(); // Calculate individual submesh bounds
        void Build();                  // Build GPU resources

        // THE MORPH PASS'S RECORD (#2091). The morph pass rewrites this
        // source's vertex buffer in place, under the same VAO, and leaves the
        // stored submesh boxes alone; every entity drawing the source draws
        // the result, and two morphing entities can compound it. A caster's
        // shadow bounds and static classification cannot predict that, so the
        // pass records what it wrote: NoteMorphWrite (after each write) grows
        // one box by every position the source now holds, never shrinking.
        // One box for the whole source, not one per submesh: the merged shadow
        // index buffer can draw a vertex of another submesh's range (position
        // welding), and per-index records would outlive a SetSubmeshes.
        void NoteMorphWrite();
        [[nodiscard]] bool IsMorphWritten() const
        {
            return m_MorphWritten;
        }
        // How many times the morph pass has rewritten this source's vertices
        // (each NoteMorphWrite). A deformed stream built from the source, for
        // ANY entity drawing it, is stale once this moves: an entity without a
        // morph of its own has no other signal that another one rewrote the
        // rest surface under it (RayTracing::DeformedSurfaceCache).
        [[nodiscard]] u64 GetMorphWriteRevision() const
        {
            return m_MorphWriteRevision;
        }
        /// Submesh `index`'s stored box, with every position a morph wrote.
        [[nodiscard]] BoundingBox GetMorphedSubmeshBounds(u32 index) const;
        /// The stored box of the whole source, with every position a morph wrote.
        [[nodiscard]] BoundingBox GetMorphedBounds() const;

        // Create a per-entity deformed-vertex overlay (#2126) that shares
        // immutable GPU streams (index, shadow index, bone influence, lightmap
        // UV) with `base` while owning its own CPU vertices, GPU vertex buffer,
        // VAOs, and morph write record. The shared `base` source is never
        // mutated. Returns nullptr when `base` is null.
        [[nodiscard]] static Ref<MeshSource> CreateDeformedOverlay(const Ref<MeshSource>& base);

        // GPU resource accessors (with lazy initialization)
        //
        // GetVertexArray deliberately does NOT assert on an unbuilt source (issue #694).
        // "Is there anything to draw?" is spelled `if (!mesh->GetVertexArray())` all over
        // the submission paths — Renderer3D::DrawMesh does exactly that and logs an error —
        // so asserting here fires on the very null-check written to avoid it, and does so
        // precisely in the cases that must degrade: a source that never built because its
        // asset was missing, or the memory-only stand-in substituted for one. The sibling
        // buffer accessors keep their asserts: nothing null-checks those, so reaching one
        // unbuilt really is a call-order bug.
        const Ref<VertexArray>& GetVertexArray() const
        {
            return m_VertexArray;
        }
        // Whether Build() actually produced GPU buffers. False on a process with no
        // graphics device at all (OloServer, a headless test): Build() keeps the CPU
        // data and returns before creating any buffer. A CPU-side deformation pass
        // that re-uploads the vertex buffer has to ask, because GetVertexBuffer()
        // below asserts rather than returning null.
        bool HasVertexBuffer() const
        {
            return m_VertexBuffer != nullptr;
        }
        const Ref<VertexBuffer>& GetVertexBuffer() const
        {
            OLO_CORE_ASSERT(m_VertexBuffer, "VertexBuffer not initialized. Call Build() first.");
            return m_VertexBuffer;
        }
        const Ref<IndexBuffer>& GetIndexBuffer() const
        {
            OLO_CORE_ASSERT(m_IndexBuffer, "IndexBuffer not initialized. Call Build() first.");
            return m_IndexBuffer;
        }

        // Bone influence buffer for rigged meshes (Hazel-style)
        const Ref<VertexBuffer>& GetBoneInfluenceBuffer() const
        {
            OLO_CORE_ASSERT(m_BoneInfluenceBuffer, "BoneInfluenceBuffer not initialized or not rigged. Call Build() first.");
            return m_BoneInfluenceBuffer;
        }
        bool HasBoneInfluenceBuffer() const
        {
            return m_BoneInfluenceBuffer != nullptr;
        }

        // Morph target support
        bool HasMorphTargets() const
        {
            return m_MorphTargets != nullptr && m_MorphTargets->GetTargetCount() > 0;
        }
        const Ref<MorphTargetSet>& GetMorphTargets() const
        {
            return m_MorphTargets;
        }
        Ref<MorphTargetSet>& GetMorphTargets()
        {
            return m_MorphTargets;
        }
        void SetMorphTargets(Ref<MorphTargetSet> morphTargets)
        {
            m_MorphTargets = std::move(morphTargets);
        }

        // Bounding volume accessors
        const BoundingBox& GetBoundingBox() const
        {
            return m_BoundingBox;
        }
        const BoundingSphere& GetBoundingSphere() const
        {
            return m_BoundingSphere;
        }

        // Shadow index buffer (position-only merge for depth-only passes)
        const TArray<u32>& GetShadowIndices() const
        {
            return m_ShadowIndices;
        }
        TArray<u32>& GetShadowIndices()
        {
            return m_ShadowIndices;
        }
        bool HasShadowIndices() const
        {
            return !m_ShadowIndices.IsEmpty();
        }
        bool HasShadowVertexArray() const
        {
            return m_ShadowVertexArray != nullptr;
        }
        const Ref<VertexArray>& GetShadowVertexArray() const
        {
            return m_ShadowVertexArray;
        }

        // Utility methods
        bool IsBuilt() const
        {
            return m_Built;
        }

        [[nodiscard]] bool IsPreOptimized() const
        {
            return m_PreOptimized;
        }
        [[nodiscard]] u64 GetGeneration() const
        {
            return m_Generation;
        }

        // Mark mesh data as already optimized (e.g., loaded from cache)
        void SetPreOptimized(bool preOptimized)
        {
            if (m_PreOptimized != preOptimized)
            {
                m_PreOptimized = preOptimized;
                m_Built = false;
            }
        }

        // Did the SOURCE FILE this MeshSource came from contain bones?
        //
        // Deliberately NOT the same question as HasBoneInfluences(), which asks whether
        // THIS object carries skinning data. The two disagree exactly where it matters:
        // a rigged file imported down the static path yields a MeshSource with no
        // influences, and nothing in the result says the file had any (issue #1272).
        //
        // Recorded at import, persisted through the .omesh cache
        // (OMeshFormat::FlagSourceRigged) and read back by AssimpMeshImporter to pick the
        // importer -- so a WARM cache answers "is this rigged?" from a header read instead
        // of a second full Assimp parse of the source file.
        [[nodiscard]] bool IsSourceRigged() const
        {
            return m_SourceIsRigged;
        }

        void SetSourceIsRigged(bool rigged)
        {
            m_SourceIsRigged = rigged;
        }

        // The model file's saved import settings (#1930), read from its sidecar at import and
        // carried by the asset pack: the auto-LOD settings ModelImporter::EnsureAutoLODGroup
        // applies to this source. Empty when the model has no sidecar.
        [[nodiscard]] const MeshImportSettings& GetImportSettings() const
        {
            return m_ImportSettings;
        }
        void SetImportSettings(const MeshImportSettings& settings)
        {
            m_ImportSettings = settings;
        }

        // Cooked virtualized-geometry cluster DAG (OVGM blob, issue #629).
        // Produced at import time and persisted through the .omesh cache's
        // VirtualMesh section; VirtualMeshRegistry deserializes it instead of
        // rebuilding the DAG from raw geometry. Empty = not cooked.
        [[nodiscard]] bool HasVirtualMeshBlob() const
        {
            return !m_VirtualMeshBlob.IsEmpty();
        }
        [[nodiscard]] std::span<const u8> GetVirtualMeshBlob() const
        {
            return { m_VirtualMeshBlob.GetData(), static_cast<sizet>(m_VirtualMeshBlob.Num()) };
        }
        void SetVirtualMeshBlob(TArray<u8> blob)
        {
            m_VirtualMeshBlob = std::move(blob);
        }
        template<typename Allocator>
        void SetVirtualMeshBlob(const std::vector<u8, Allocator>& blob)
        {
            m_VirtualMeshBlob.Reset();
            m_VirtualMeshBlob.Append(blob);
        }

        // Asset interface
        static AssetType GetStaticType()
        {
            return AssetType::MeshSource;
        }
        AssetType GetAssetType() const override
        {
            return GetStaticType();
        }

      private:
        void BuildVertexBuffer();
        void BuildIndexBuffer();
        void BuildBoneInfluenceBuffer(); // New: build separate bone influence buffer
        void BuildLightmapUVBuffer();    // Lightmap UV2 stream (issue #439)
        void BuildShadowIndexBuffer();   // Build shadow IBO + VAO for depth-only passes

      private:
        // Core mesh data
        TArray<Vertex> m_Vertices;
        TArray<u32> m_Indices;
        TArray<Submesh> m_Submeshes;
        BoundingBox m_MorphWrittenBounds; // NoteMorphWrite: every position written
        bool m_MorphWritten = false;
        u64 m_MorphWriteRevision = 0;       // NoteMorphWrite calls
        TMap<u32, AssetHandle> m_Materials; // Material mapping for submeshes (asset-pack path)
        MeshImportSettings m_ImportSettings;
        TArray<Ref<Material>> m_ImportedMaterials; // Materials from the source file, by Submesh::m_MaterialIndex

        // Rigging data (Hazel-style: separated from vertex data)
        Ref<Skeleton> m_Skeleton;
        TArray<BoneInfo> m_BoneInfo;
        TArray<BoneInfluence> m_BoneInfluences; // One per vertex, separate from vertex data

        // Morph target data
        Ref<MorphTargetSet> m_MorphTargets;

        // Lightmap UV channel (issue #439) — see the accessors above for the contract
        TArray<glm::vec2> m_LightmapUVs;

        // GPU resources (similar to current Mesh class)
        Ref<VertexArray> m_VertexArray;
        Ref<VertexBuffer> m_VertexBuffer;
        Ref<IndexBuffer> m_IndexBuffer;
        Ref<VertexBuffer> m_BoneInfluenceBuffer;
        Ref<VertexBuffer> m_LightmapUVBuffer;
        // 8-byte constant stub bound at a_TexCoord2's location when a STATIC
        // mesh has no UV2 stream, so every static VAO exposes the same
        // attribute layout — a program reading an attribute that is enabled
        // on one mesh and disabled on the next makes NVIDIA specialize a
        // vertex-shader variant per layout (GL debug id 131218). See
        // VertexArray::AddConstantVertexBuffer.
        Ref<VertexBuffer> m_LightmapUVStubBuffer;
        // Shadow rendering (depth-only pass with position-merged indices)
        TArray<u32> m_ShadowIndices;
        Ref<VertexArray> m_ShadowVertexArray;
        Ref<IndexBuffer> m_ShadowIndexBuffer;
        // Bounding volumes
        BoundingBox m_BoundingBox;
        BoundingSphere m_BoundingSphere;

        // Cooked OVGM cluster-DAG blob (see accessors above)
        TArray<u8> m_VirtualMeshBlob;

        bool m_Built = false;
        bool m_PreOptimized = false;
        bool m_SourceIsRigged = false; // Source file contained bones or morph targets (see IsSourceRigged)
        u64 m_Generation = 0;
    };
} // namespace OloEngine

namespace OloEngine
{
    // Numerical transforms/indices and two heap-owning FString names, no self pointers.
    template<>
    struct TIsTriviallyRelocatable<Submesh>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Submesh::m_Transform)> &&
                                      TIsTriviallyRelocatable_V<decltype(Submesh::m_LocalTransform)> &&
                                      TIsTriviallyRelocatable_V<decltype(Submesh::m_BoundingBox)> &&
                                      TIsTriviallyRelocatable_V<decltype(Submesh::m_BaseVertex)> &&
                                      TIsTriviallyRelocatable_V<decltype(Submesh::m_BaseIndex)> &&
                                      TIsTriviallyRelocatable_V<decltype(Submesh::m_MaterialIndex)> &&
                                      TIsTriviallyRelocatable_V<decltype(Submesh::m_IndexCount)> &&
                                      TIsTriviallyRelocatable_V<decltype(Submesh::m_VertexCount)> &&
                                      TIsTriviallyRelocatable_V<decltype(Submesh::m_NodeName)> &&
                                      TIsTriviallyRelocatable_V<decltype(Submesh::m_MeshName)> &&
                                      TIsTriviallyRelocatable_V<decltype(Submesh::m_IsRigged)>;
    };
} // namespace OloEngine
