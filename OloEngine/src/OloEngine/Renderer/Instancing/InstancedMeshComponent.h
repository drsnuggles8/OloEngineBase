#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Asset/Asset.h"                      // AssetHandle
#include "OloEngine/Animation/AnimatedMeshComponents.h" // MeshPrimitive
#include "OloEngine/Renderer/Instancing/InstanceData.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Scene/ComponentReflection.h" // OLO_SERIALIZE marker

#include <algorithm>
#include <cmath>
#include <span>
#include <unordered_set>
#include "OloEngine/Containers/Array.h"

namespace OloEngine
{
    // @brief Entity-owned dense instance batch.
    //
    // A single entity holding many copies of the same mesh+material — the
    // "10,000 trees in a clearing" case that auto-batching of separate
    // MeshComponent entities can't cover efficiently. Each entry in `Instances`
    // is a fully-resolved world-space InstanceData (Transform, Color, ...),
    // uploaded into the renderer's InstanceBuffer SSBO and drawn through a
    // single DrawMeshInstanced packet (chunked at MaxMeshInstances when the
    // count exceeds the per-batch cap). With a LODGroupComponent beside it each
    // instance takes its own level of detail, one packet per level in use (#2354).
    //
    // Lifetime / ownership:
    //   - `MeshSource` is shared between all instances; null entries are
    //     skipped by the scene renderer rather than crashing.
    //   - `OverrideMaterial`, if set, takes precedence over the entity's
    //     MaterialComponent. Leave null to fall back to MaterialComponent or
    //     the engine default.
    //   - `Instances` is the authoritative transform list. The entity's own
    //     TransformComponent is NOT applied on top — instances live in world
    //     space. (Parented authoring tools can pre-multiply at write time.)
    //
    // Serialization, editor inspector, and scripting bindings are added in
    // Part of the GPU instancing rollout — the component is C++-only for
    // now.
    struct InstancedMeshComponent
    {
        // The high bit distinguishes placement-asset instances from inline
        // instances when both lists are merged under one component entity.
        static constexpr u64 AssetStableIDNamespace = u64{ 1 } << 63;

        // Assign persistent IDs to legacy/default records and repair duplicate
        // or out-of-domain authored IDs. Existing valid IDs never change, so
        // inserting or erasing another record preserves temporal identity.
        [[nodiscard]] static bool EnsureStableIDs(std::span<InstanceData> instances)
        {
            std::unordered_set<u64> used;
            used.reserve(instances.size());

            bool changed = false;
            for (auto& instance : instances)
            {
                if (instance.StableID == 0 || instance.StableID >= AssetStableIDNamespace ||
                    !used.insert(instance.StableID).second)
                {
                    instance.StableID = 0;
                    changed = true;
                }
            }

            u64 candidate = 1;
            for (auto& instance : instances)
            {
                if (instance.StableID != 0)
                {
                    continue;
                }

                while (used.contains(candidate))
                {
                    ++candidate;
                }
                instance.StableID = candidate;
                used.insert(candidate);
                ++candidate;
            }
            return changed;
        }

        Ref<MeshSource> MeshSource;

        // Engine primitive to use when MeshSource is not explicitly assigned —
        // mirrors MeshComponent's pattern. SceneSerializer creates the
        // matching MeshSource from this primitive at deserialize time when
        // MeshSource is null. Useful for demo scenes that want a cube/plane/
        // cone instance batch without authoring a separate mesh asset.
        MeshPrimitive Primitive = MeshPrimitive::None;

        Ref<class Material> OverrideMaterial;

        // Baked-GI receiver flag (issue #867), the InstancedMeshComponent twin
        // of MeshComponent::m_LightmapStatic. This is the receiver the whole
        // issue exists for: dense static props are the lightmap use case, and
        // each instance sits in different world space receiving a different
        // bounce, so the bake emits ONE REGION PER INSTANCE keyed by that
        // instance's StableID (see LightmapEntityEntry in
        // Renderer/LightmapAsset.h). Atlas pressure therefore rises with the
        // instance count — a 200-instance batch wants 200 regions, which is
        // what the multi-page atlas (issue #868) is for.
        bool LightmapStatic = false;

        // Inline placement list authored at runtime / via scripting. Always
        // rendered. Combined with PlacementAssetHandle's instances at draw
        // time (asset instances are appended to this list).
        TArray<InstanceData> Instances;

        // Producer intent retained for lift tools. All placements now consume
        // their records, including batches above the compute-cull threshold.
        OLO_SERIALIZE(Skip)
        bool UseGPUSceneHistory = false;

        // Optional reference to an authored .oloinstances placement asset.
        // Scene render loop loads the asset (if handle valid) and includes
        // its instances in the per-frame draw. Useful for sharing dense
        // placements (foliage / debris / crowds) across scenes.
        AssetHandle PlacementAssetHandle = 0;

        bool FrustumCullPerInstance = true; // Cull instances individually before upload; off draws every one
        bool CastShadows = true;            // Submit shadow-caster entries for visible instances
        // An instance further than this from the culling camera, by its transform's
        // position, is not in the frame at all: no draw, shadow, probe capture or ray
        // tracing record. World metres; 0 disables distance culling.
        f32 CullDistance = 0.0f;

        // The instances within `distance` of `viewer`: `all` itself when there is nothing to
        // leave out, else copies in `kept`. `inlineCount` says how many of the first ones are
        // inline and follows the selection.
        [[nodiscard]] static std::span<const InstanceData> WithinCullDistance(std::span<const InstanceData> all, const glm::vec3& viewer, f32 distance,
                                                                              TArray<InstanceData>& kept, sizet& inlineCount)
        {
            if (!std::isfinite(distance) || distance <= 0.0f)
                return all;
            const auto isNear = [&](const InstanceData& instance)
            {
                const glm::vec3 offset = glm::vec3(instance.Transform[3]) - viewer;
                return glm::dot(offset, offset) <= distance * distance;
            };
            if (std::ranges::all_of(all, isNear))
                return all;
            kept.Reset();
            sizet keptInline = 0;
            for (sizet i = 0; i < all.size(); ++i)
            {
                if (!isNear(all[i]))
                    continue;
                kept.Add(all[i]);
                keptInline += i < inlineCount ? 1 : 0;
            }
            inlineCount = keptInline;
            return { kept.GetData(), static_cast<sizet>(kept.Num()) };
        }

        // Render-path merge cache — Scene's render loop builds this lazily by
        // concatenating `Instances` with the placement asset's instances, then
        // reuses it frame-to-frame as long as none of the inputs have changed.
        // Avoids the per-frame `vector<InstanceData>` copy that the merge
        // requires (dominated by the 256 B / element memcpy for thousands of
        // instances). Internal — do not write from user code; not serialized.
        //
        // Invalidation fingerprint covers: inline `Instances.size()` and data
        // pointer, `PlacementAssetHandle`, the asset's instance count and data
        // pointer (catches hot-reload that swaps the backing storage even when
        // size is unchanged), and the scene's accumulated `WorldOrigin` offset
        // applied to asset-backed instances (issue #2039). In-place edits to
        // `Instances[i]` that keep size + pointer stable are NOT detected —
        // call `InvalidateMergedCache()` explicitly when scripting mutates
        // contents without changing size.
        struct MergedCache
        {
            TArray<InstanceData> Data;
            sizet InlineSize = 0;
            const InstanceData* InlineDataPtr = nullptr;
            AssetHandle PlacementHandle = 0;
            sizet AssetSize = 0;
            const InstanceData* AssetDataPtr = nullptr;
            // Accumulated Scene::m_WorldOrigin applied to asset-backed
            // instances when `Data` was built (issue #2039). A rebase changes
            // the scene's origin, invalidating the cache so asset-backed
            // placements re-merge at the new offset and shifted inline
            // placements are copied fresh.
            glm::vec3 WorldOrigin{ 0.0f };
            // SceneLightmapRuntime resolve generation whose regions are already
            // written into the instance buffer (issue #867). Zero means "no
            // regions applied". Paired with `LightmapRegionsDirty` so resetting
            // or rebuilding the cache still forces reconciliation even when the
            // wanted generation is 0 (e.g. LightmapStatic cleared before a
            // rebase, or a mixed batch copying previously stamped inline lanes).
            u64 LightmapResolveGeneration = 0;
            bool LightmapRegionsDirty = false;
            // Whether Scene's render loop has already said that this
            // component's instances carry an alpha the renderer does not apply
            // (issue #1691). Cleared when a looked-at set has none, so a
            // component that gains one again is reported again.
            bool IgnoredAlphaReported = false;
        };
        // Runtime-derived cache — never serialized, and (Skip) never MCP-writable:
        // sub-object addressing would otherwise expose _MergedCache.PlacementHandle as
        // a writable field, and desynchronising the invalidation fingerprint from the
        // data it fingerprints makes the renderer reuse a stale instance buffer.
        OLO_SERIALIZE(Skip)
        MergedCache _MergedCache;

        // Drop the cache so the next render-loop pass rebuilds it.
        void InvalidateMergedCache()
        {
            _MergedCache.InlineSize = static_cast<sizet>(-1); // sentinel — never matches a real size
        }

        // A negative clip index inherits the batch animation. Changing clips
        // keeps the placement's transform, picking ID and temporal identity.
        bool SetInstanceAnimation(i32 index, i32 clipIndex, f32 phase)
        {
            if (index < 0 || index >= Instances.Num() || clipIndex < -1 || !std::isfinite(phase))
                return false;
            Instances[index].SetCrowdClipIndex(clipIndex);
            Instances[index].Custom = phase;
            InvalidateMergedCache();
            return true;
        }
    };
} // namespace OloEngine
