#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/BoundingVolume.h"
#include "OloEngine/Renderer/GPUScene/GPUSceneTypes.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/Model.h"
#include "OloEngine/Renderer/RHI/RHITypes.h"

#include <glm/glm.hpp>

#include <map>
#include <unordered_map>
#include <utility>

namespace OloEngine
{
    class Material;
    class MaterialOverrideCache;

    // What a ModelComponent entity gives the renderer besides its colour draws:
    // one GPU Scene record, one shadow caster and one DDGI caster per mesh.
    // KESTREL's 3,717 lift and building meshes were resolved, keyed, bounded and
    // staged again every frame although nothing about them changed (#2106).
    //
    // Submit always emits from the entity's entry here, so a kept entry and a
    // rebuilt one go through the same code. An entry is
    //   * reused while the entity has the same model with the same meshes, built
    //     GPU buffers, override, patches and imported materials;
    //   * moved, which recomputes bounds and stages the records, when only the
    //     transform changed;
    //   * rebuilt otherwise, and every frame for a model with a morph target set,
    //     whose vertices change under an unchanged description.
    // Material CONTENT is not part of an entry: it is read once per material and
    // view frame, so an edit in place shows at once.
    //
    // Scene-owned, one per Scene. Levers::RestageModelRecords rebuilds every
    // entry every frame.
    class ModelRecordCache
    {
      public:
        // One view's submissions. End drops the entries it did not submit.
        void BeginView();
        void EndView();

        // Appends one draw link per mesh of `model`, in mesh order; a null mesh
        // and a mesh without a record get GPUSceneDrawLinkNone.
        void Submit(u64 stableEntityId, const Ref<Model>& model, const glm::mat4& transform, const Material* overrideMaterial,
                    const MaterialOverrideCache* materialPatches, const Material& defaultMaterial, bool castShadows,
                    TArray<u32>& outLinks);

      private:
        // One material as one record key: the parts of it the casters read, as of
        // view frame `View`.
        struct MaterialUse
        {
            u64 View = 0;
            bool CastsShadows = false;
            bool Opaque = false;
            bool TwoSided = false;
            glm::vec4 BaseColor{ 1.0f };
            RHI::ResourceHandle AlbedoTexture{};
        };
        using MaterialIdentity = std::pair<const Material*, GPUSceneMaterialKey>;

        struct CachedMesh
        {
            Ref<Mesh> Source; // null for a mesh the importer refused
            // What Source named: SetMeshSource and SetSubmeshIndex change it in place.
            Ref<MeshSource> Geometry;
            u32 SubmeshIndex = 0;
            const Material* Imported = nullptr;
            const Material* Resolved = nullptr;
            GPUSceneMaterialKey MaterialKey;
            MaterialUse* Use = nullptr; // node of m_Materials
            u32 MaterialSlot = 0;
            u32 IndexCount = 0;
            u32 BaseIndex = 0;
            RHI::ResourceHandle VertexArray{};
            RHI::ResourceHandle ShadowVertexArray{};
            BoundingBox LocalBounds;
            BoundingBox LocalShadowBounds;
            BoundingBox WorldBounds;
            BoundingBox WorldShadowBounds;
            bool Deforming = false;
        };
        friend struct TIsTriviallyRelocatable<CachedMesh>;

        struct SourceStamp
        {
            Ref<MeshSource> Source;
            u64 Generation = 0;
        };
        friend struct TIsTriviallyRelocatable<SourceStamp>;

        struct Entry
        {
            Ref<Model> Source;
            glm::mat4 Transform{ 1.0f };
            const Material* Override = nullptr;
            const Material* Default = nullptr;
            u64 View = 0;
            bool Reusable = false;   // false: rebuild it next time whatever happens
            bool Retainable = false; // every mesh has a record
            TArray<CachedMesh> Meshes;
            TArray<SourceStamp> Sources;
            TArray<GPUSceneInstanceKey> RecordKeys;
        };

        [[nodiscard]] static bool StillDescribes(const Entry& entry, const Ref<Model>& model, const Material* overrideMaterial,
                                                 const MaterialOverrideCache* materialPatches, const Material& defaultMaterial);
        void Rebuild(Entry& entry, u64 stableEntityId, const Ref<Model>& model, const Material* overrideMaterial,
                     const MaterialOverrideCache* materialPatches, const Material& defaultMaterial);
        static void Move(Entry& entry, const glm::mat4& transform);
        void ReadMaterial(CachedMesh& mesh) const;

        u64 m_View = 0;
        std::unordered_map<u64, Entry> m_Entries;
        std::map<MaterialIdentity, MaterialUse> m_Materials;
    };

    // Refs own no pointers into themselves and the rest are plain values.
    template<>
    struct TIsTriviallyRelocatable<ModelRecordCache::CachedMesh>
    {
        using Row = ModelRecordCache::CachedMesh;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Row::Source)> &&
                                      TIsTriviallyRelocatable_V<decltype(Row::Geometry)> &&
                                      TIsTriviallyRelocatable_V<decltype(Row::MaterialKey)> &&
                                      TIsTriviallyRelocatable_V<decltype(Row::VertexArray)> &&
                                      TIsTriviallyRelocatable_V<decltype(Row::LocalBounds)>;
    };
    template<>
    struct TIsTriviallyRelocatable<ModelRecordCache::SourceStamp>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(ModelRecordCache::SourceStamp::Source)>;
    };
} // namespace OloEngine
