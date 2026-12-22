#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/GPUScene/GPUSceneDrawLink.h"
#include "OloEngine/Renderer/LOD.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Templates/UnrealTypeTraits.h"

#include <glm/glm.hpp>

#include <limits>

// The value types of a mesh batch (Renderer3D::SubmitMeshesParallel). Outside
// Renderer3D so that Model can append to a batch without including it.
namespace OloEngine
{
    class Material;

    // Descriptor for a single mesh of a batch.
    struct MeshSubmitDesc
    {
        Ref<OloEngine::Mesh> Mesh;
        glm::mat4 Transform = glm::mat4(1.0f);
        // The resolved material, borrowed: it must outlive the
        // SubmitMeshesParallel call and must not change during it, because the
        // call resolves each distinct material once. A pointer, not a copy
        // (#2088): Material's copy clones its uniform maps and texture
        // references, and Model::DrawParallel copied it twice per mesh -- about
        // 10 ms of a 30 ms frame for the KESTREL stress scene's 3,700 lift and
        // building meshes on Vulkan. Never null.
        const Material* MaterialData = nullptr;
        bool IsStatic = true;
        i32 EntityID = -1; // Entity ID for picking (-1 = no entity)
        u32 DrawLink = GPUSceneDrawLinkNone;
        // For LOD selection
        const LODGroup* LODGroupPtr = nullptr;
        // Baked lightmap atlas region for this draw (issue #867): uv2 * xy +
        // zw, with the atlas page in the integer part of `.z`. All zeros --
        // the default -- is the shader's "no lightmap" sentinel, so a caller
        // that knows nothing about baked GI needs no change. Patched onto
        // the produced DrawMeshCommand exactly as Scene.cpp's
        // SubmitMeshSourceClassic patches the classic mesh path's.
        glm::vec4 LightmapScaleOffset = glm::vec4(0.0f);
    };

    // What the thread-safe half of a mesh draw decided (Renderer3D::SelectMeshDraw).
    struct MeshDrawSelection
    {
        enum class Outcome : u8
        {
            Draw,
            CoveredByProxy, // another submesh's draw carries this entity's proxy level (#1933)
            Culled,
        };

        Ref<Mesh> Drawn; // the selected level's mesh
        LODSelectionResult LOD;
        Outcome Result = Outcome::Draw;
        u32 OcclusionQueryIndex = std::numeric_limits<u32>::max();
    };

    // Ref and AssetHandle own no pointers into themselves; the rest are plain values.
    template<>
    struct TIsTriviallyRelocatable<MeshSubmitDesc>
    {
        using Desc = MeshSubmitDesc;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Desc::Mesh)> &&
                                      TIsTriviallyRelocatable_V<decltype(Desc::Transform)> &&
                                      TIsTriviallyRelocatable_V<decltype(Desc::MaterialData)> &&
                                      TIsTriviallyRelocatable_V<decltype(Desc::IsStatic)> &&
                                      TIsTriviallyRelocatable_V<decltype(Desc::EntityID)> &&
                                      TIsTriviallyRelocatable_V<decltype(Desc::DrawLink)> &&
                                      TIsTriviallyRelocatable_V<decltype(Desc::LODGroupPtr)> &&
                                      TIsTriviallyRelocatable_V<decltype(Desc::LightmapScaleOffset)>;
    };

    template<>
    struct TIsTriviallyRelocatable<MeshDrawSelection>
    {
        using Selection = MeshDrawSelection;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Selection::Drawn)> &&
                                      TIsTriviallyRelocatable_V<decltype(Selection::LOD)> &&
                                      TIsTriviallyRelocatable_V<decltype(Selection::Result)> &&
                                      TIsTriviallyRelocatable_V<decltype(Selection::OcclusionQueryIndex)>;
    };
} // namespace OloEngine
