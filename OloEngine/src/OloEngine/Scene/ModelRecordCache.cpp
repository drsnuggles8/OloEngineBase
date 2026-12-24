#include "OloEnginePCH.h"
#include "OloEngine/Scene/ModelRecordCache.h"

#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/DDGI/DDGIProbeUpdatePass.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/SkinnedPoseBounds.h"
#include "OloEngine/Renderer/SubmeshMaterialResolve.h"

#include <algorithm>
#include <span>

namespace OloEngine
{
    namespace
    {
        // A source a morph rewrites (#2091): its record and its casters describe
        // vertices that change in place, so nothing about it is static.
        [[nodiscard]] bool Deforms(const MeshSource& source)
        {
            return source.HasMorphTargets() || source.IsMorphWritten();
        }
    } // namespace

    void ModelRecordCache::BeginView()
    {
        ++m_View;
    }

    void ModelRecordCache::EndView()
    {
        std::erase_if(m_Entries, [this](const auto& row)
                      { return row.second.View != m_View; });
        // Every surviving entry read its materials this view, so none of them
        // points at a node erased here.
        std::erase_if(m_Materials, [this](const auto& row)
                      { return row.second.View != m_View; });
    }

    bool ModelRecordCache::StillDescribes(const Entry& entry, const Ref<Model>& model, const Material* overrideMaterial,
                                          const MaterialOverrideCache* materialPatches, const Material& defaultMaterial)
    {
        if (!entry.Reusable || entry.Source != model || entry.Override != overrideMaterial || entry.Default != &defaultMaterial)
            return false;
        for (const SourceStamp& stamp : entry.Sources)
        {
            if (!stamp.Source->IsBuilt() || stamp.Source->GetGeneration() != stamp.Generation || Deforms(*stamp.Source))
                return false;
        }

        const auto& meshes = model->GetMeshes();
        const auto& materials = model->GetMaterials();
        if (meshes.size() != static_cast<sizet>(entry.Meshes.Num()))
            return false;
        for (sizet i = 0; i < meshes.size(); ++i)
        {
            const CachedMesh& mesh = entry.Meshes[static_cast<i32>(i)];
            if (meshes[i].Raw() != mesh.Source.Raw() || meshes[i]->GetMeshSource() != mesh.Geometry ||
                meshes[i]->GetSubmeshIndex() != mesh.SubmeshIndex)
            {
                return false;
            }
            const Material* imported = mesh.MaterialSlot < materials.size() ? materials[mesh.MaterialSlot].Raw() : nullptr;
            if (imported != mesh.Imported)
                return false;
            // The patched copy is rebuilt when the entity's override list changes.
            if (&ResolveSubmeshMaterial(overrideMaterial, ResolveMaterialPatch(materialPatches, imported), imported,
                                        defaultMaterial) != mesh.Resolved)
            {
                return false;
            }
        }
        return true;
    }

    void ModelRecordCache::Rebuild(Entry& entry, u64 stableEntityId, const Ref<Model>& model, const Material* overrideMaterial,
                                   const MaterialOverrideCache* materialPatches, const Material& defaultMaterial)
    {
        const auto& meshes = model->GetMeshes();
        const auto& materials = model->GetMaterials();
        entry.Source = model;
        entry.Override = overrideMaterial;
        entry.Default = &defaultMaterial;
        entry.Reusable = true;
        entry.Retainable = false;
        entry.Sources.Reset();
        entry.Meshes.Reset();
        entry.Meshes.Reserve(static_cast<i32>(meshes.size()));
        for (const Ref<Mesh>& source : meshes)
        {
            CachedMesh& mesh = entry.Meshes.AddDefaulted_GetRef();
            if (!source)
            {
                entry.Reusable = false;
                continue;
            }
            mesh.Source = source;
            mesh.Geometry = source->GetMeshSource();
            mesh.SubmeshIndex = source->GetSubmeshIndex();

            // A model keeps its material table on the Model, not on the mesh
            // source — a cold-loaded model's per-mesh sources carry no imported
            // materials at all — so the imported material and its slot are named
            // explicitly. Resolved off the mesh source instead, every Sponza
            // submesh would be staged under the flat engine default.
            mesh.MaterialSlot = source->GetSubmesh().m_MaterialIndex;
            mesh.Imported = mesh.MaterialSlot < materials.size() ? materials[mesh.MaterialSlot].Raw() : nullptr;
            const Material* patched = ResolveMaterialPatch(materialPatches, mesh.Imported);
            mesh.Resolved = &ResolveSubmeshMaterial(overrideMaterial, patched, mesh.Imported, defaultMaterial);
            const Ref<MeshSource>& meshSource = mesh.Geometry;
            mesh.MaterialKey = Renderer3D::ResolveGPUSceneMaterialKey(overrideMaterial, patched, stableEntityId, meshSource,
                                                                      mesh.Imported, mesh.MaterialSlot);
            mesh.Use = &m_Materials[MaterialIdentity{ mesh.Resolved, mesh.MaterialKey }];

            mesh.IndexCount = source->GetIndexCount();
            mesh.BaseIndex = source->GetBaseIndex();
            mesh.LocalBounds = source->GetBoundingBox();
            mesh.LocalShadowBounds = source->GetShadowBoundingBox();
            if (!meshSource || !meshSource->IsBuilt())
            {
                entry.Reusable = false;
                continue;
            }
            if (const Ref<VertexArray>& vertexArray = meshSource->GetVertexArray())
                mesh.VertexArray = vertexArray->GetRHIHandle();
            if (meshSource->HasShadowVertexArray())
                mesh.ShadowVertexArray = meshSource->GetShadowVertexArray()->GetRHIHandle();
            if (Deforms(*meshSource))
            {
                mesh.Deforming = true;
                entry.Reusable = false;
                if (meshSource->HasMorphTargets())
                {
                    mesh.LocalShadowBounds =
                        MorphPaddedBounds(mesh.LocalShadowBounds, meshSource->GetMorphTargets()->GetMaxDisplacement());
                }
            }
            // The meshes of a warm-loaded model are views into one source.
            const bool known = std::ranges::any_of(entry.Sources, [&meshSource](const SourceStamp& stamp)
                                                   { return stamp.Source == meshSource; });
            if (!known)
                entry.Sources.Add(SourceStamp{ meshSource, meshSource->GetGeneration() });
        }
    }

    void ModelRecordCache::Move(Entry& entry, const glm::mat4& transform)
    {
        entry.Transform = transform;
        for (CachedMesh& mesh : entry.Meshes)
        {
            mesh.WorldBounds = mesh.LocalBounds.Transform(transform);
            mesh.WorldShadowBounds = mesh.LocalShadowBounds.Transform(transform);
        }
    }

    void ModelRecordCache::ReadMaterial(CachedMesh& mesh) const
    {
        MaterialUse& use = *mesh.Use;
        if (use.View == m_View)
            return;
        const Material& material = *mesh.Resolved;
        use.View = m_View;
        use.CastsShadows = MaterialCastsShadows(material);
        use.Opaque = material.GetAlphaMode() == AlphaMode::Opaque;
        use.TwoSided = material.GetFlag(MaterialFlag::TwoSided);
        use.BaseColor = material.GetBaseColorFactor();
        use.AlbedoTexture = material.GetAlbedoMap() ? material.GetAlbedoMap()->GetRHIHandle() : RHI::NullResource;
        Renderer3D::ExtractGPUSceneMaterial(mesh.MaterialKey, material);
    }

    void ModelRecordCache::Submit(u64 stableEntityId, const Ref<Model>& model, const glm::mat4& transform,
                                  const Material* overrideMaterial, const MaterialOverrideCache* materialPatches,
                                  const Material& defaultMaterial, bool castShadows, TArray<u32>& outLinks)
    {
        Entry& entry = m_Entries[stableEntityId];
        entry.View = m_View;
        bool unchanged = !Levers::RestageModelRecords() &&
                         StillDescribes(entry, model, overrideMaterial, materialPatches, defaultMaterial);
        if (!unchanged)
            Rebuild(entry, stableEntityId, model, overrideMaterial, materialPatches, defaultMaterial);
        if (!unchanged || !Math::BitwiseEqual(entry.Transform, transform))
        {
            Move(entry, transform);
            unchanged = false;
        }

        // Materials first: the commit resolves a record's material slot from this
        // frame's staging, and the path tracer drops a submesh whose material was
        // not noted before it.
        for (CachedMesh& mesh : entry.Meshes)
        {
            if (mesh.Source)
                ReadMaterial(mesh);
        }

        const i32 firstLink = outLinks.Num();
        const std::span<const GPUSceneInstanceKey> keys{ entry.RecordKeys.GetData(),
                                                         static_cast<sizet>(entry.RecordKeys.Num()) };
        if (!unchanged || !entry.Retainable || !Renderer3D::RetainGPUSceneStaticGroup(stableEntityId, keys, outLinks))
        {
            entry.Retainable = true;
            entry.RecordKeys.Reset();
            Renderer3D::BeginGPUSceneStaticGroup(stableEntityId);
            for (const CachedMesh& mesh : entry.Meshes)
            {
                u32 link = GPUSceneDrawLinkNone;
                if (mesh.Source)
                {
                    // The model's node transforms are baked into its vertices
                    // (Assimp's aiProcess_PreTransformVertices) and
                    // Model::AppendDraws places every mesh with the entity
                    // transform alone, so the entity transform IS each submesh's
                    // world transform. Anything else here would put the traced
                    // geometry where the raster frame did not draw it — counters
                    // up, shadows in the wrong place.
                    link = Renderer3D::ExtractGPUSceneMesh(stableEntityId, 0, mesh.Source->GetMeshSource(),
                                                           mesh.Source->GetSubmeshIndex(), transform, mesh.MaterialKey,
                                                           GPUSceneDrawLinkRequest::Link);
                }
                else
                {
                    // Model::ProcessMesh returns null on a mesh it refuses (index
                    // or vertex count past u32, no material mapping) and
                    // ProcessNode pushes that null into the mesh list unfiltered,
                    // so this is real authored geometry that produced no record.
                    // It never reaches ExtractGPUSceneMesh to be counted there, so
                    // count it here or the scene inventory silently loses a mesh.
                    Renderer3D::ReportUnsupportedGPUScene(GPUSceneUnsupportedCategory::NotExtractable);
                }
                if (link == GPUSceneDrawLinkNone)
                    entry.Retainable = false; // and counted again next frame
                else
                    entry.RecordKeys.Add(Renderer3D::GetStagedGPUSceneInstanceKey(link));
                outLinks.Add(link);
            }
            Renderer3D::EndGPUSceneStaticGroup();
        }

        const bool collectDDGI = Renderer3D::IsDDGICollectingCasters();
        if (!castShadows && !collectDDGI)
            return;
        for (i32 i = 0; i < entry.Meshes.Num(); ++i)
        {
            const CachedMesh& mesh = entry.Meshes[i];
            if (!mesh.VertexArray.IsValid())
                continue;
            const MaterialUse& material = *mesh.Use;
            if (collectDDGI && material.Opaque)
            {
                DDGIMeshCaster caster;
                caster.vaoID = mesh.VertexArray;
                caster.indexCount = mesh.IndexCount;
                caster.baseIndex = mesh.BaseIndex;
                caster.transform = transform;
                caster.worldBounds = mesh.WorldBounds;
                caster.baseColor = material.BaseColor;
                caster.albedoTextureID = material.AlbedoTexture;
                caster.twoSided = material.TwoSided;
                Renderer3D::AddDDGICaster(caster);
            }
            // ShadowDepth.glsl has no UV/albedo sampling, so an alpha-masked
            // banner would otherwise project its full geometry as a solid
            // shadow. Skip until a separate alpha-aware shadow shader exists.
            if (castShadows && material.CastsShadows)
            {
                Renderer3D::AddMeshShadowCaster(mesh.VertexArray, mesh.IndexCount, mesh.BaseIndex, transform,
                                                mesh.ShadowVertexArray, mesh.WorldShadowBounds, material.TwoSided, 0xFFu,
                                                mesh.Deforming, outLinks[firstLink + i]);
            }
        }
    }
} // namespace OloEngine
