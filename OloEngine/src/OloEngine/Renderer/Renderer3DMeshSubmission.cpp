#include "OloEnginePCH.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Animation/Skeleton.h"
#include "OloEngine/Renderer/DeferredForwardOverlayRoute.h"
#include "OloEngine/Renderer/Crowd/CrowdCull.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/GltfPhysicalMaterial.h"
#include "OloEngine/Renderer/MaterialFiltering.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Renderer3DInternal.h"
#include "OloEngine/Renderer/Renderer3DDrawHelpers.h"
#include "OloEngine/Renderer/Instancing/GPUFrustumCuller.h"
#include "OloEngine/Renderer/Instancing/LinkedInstancePackets.h"
#include "OloEngine/Renderer/Instancing/RopeRenderer.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Occlusion/OcclusionCuller.h"
#include "OloEngine/Renderer/Occlusion/OcclusionQueryPool.h"
#include "OloEngine/Renderer/Occlusion/OcclusionState.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/SkinLayeredSpecular.h"
#include "OloEngine/Renderer/SkinOcularSurface.h"
#include "OloEngine/Renderer/SkinOralSurface.h"
#include "OloEngine/Renderer/SkinTransmission.h"
#include "OloEngine/Renderer/SubmeshMaterialResolve.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/Commands/DrawKey.h"
#include "OloEngine/Renderer/Commands/FrameDataBuffer.h"
#include "OloEngine/Renderer/Commands/FrameResourceManager.h"
#include "OloEngine/Renderer/Commands/RenderCommand.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualMeshRegistry.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Task/ParallelFor.h"

#include <algorithm>
#include <array>
#include <functional>
#include <limits>
#include <mutex>
#include <numeric>
#include <string_view>
#include <unordered_map>

#include <atomic>

namespace
{
    // THE ONE PLACE the "this material has no G-Buffer representation" rule is
    // applied to a draw: transmission (issue #970) and alpha blending (issue
    // #1404). The decision itself is the pure SelectDeferredForwardOverlayRoute
    // in DeferredForwardOverlayRoute.h, which says why each goes to
    // ForwardOverlayPass; this wrapper feeds it a material and reports the case
    // where there is nowhere correct to send the draw.
    //
    // WHY IT IS A FUNCTION RATHER THAN REPEATED AT EACH SITE. Three submission
    // paths choose a shader — ResolveMeshDrawMaterial (DrawMesh and the mesh
    // batches), SelectInstancedShaderRouting and DrawAnimatedMesh — and every one
    // of them has to make the SAME decision, or a transmissive or blended material renders wrong on
    // whichever path a given scene happens to take. The first cut of #970 wrote
    // the rule inline at two of them and left the skinned and parallel paths
    // silently opaque; that is the same class of divergence issue #515's
    // routing bug came from.
    //
    // Returns true when the caller must shade with `forwardShader` and reroute
    // the draw to ForwardOverlayPass. When there is nowhere correct to send it,
    // the draw is COUNTED (transmissive) and warned once rather than quietly
    // written into the G-Buffer (CLAUDE.md, no silent fallbacks).
    [[nodiscard]] bool ShouldRerouteToForwardOverlay(const OloEngine::Material& material, bool deferred,
                                                     bool hasForwardOverlayPass,
                                                     const OloEngine::Ref<OloEngine::Shader>& forwardShader)
    {
        const OloEngine::DeferredForwardOverlayInputs inputs{
            .Deferred = deferred,
            .Blended = material.GetFlag(OloEngine::MaterialFlag::Blend),
            .Transmissive = material.IsTransmissive(),
            .HasForwardOverlayPass = hasForwardOverlayPass,
            .HasForwardShader = static_cast<bool>(forwardShader),
        };
        switch (OloEngine::SelectDeferredForwardOverlayRoute(inputs))
        {
            case OloEngine::DeferredForwardOverlayRoute::ForwardOverlay:
                return true;
            case OloEngine::DeferredForwardOverlayRoute::Unavailable:
                if (inputs.Transmissive)
                    OloEngine::NoteTransmissiveDrawWithoutForwardOverlay();
                if (inputs.Blended)
                {
                    static std::atomic<bool> s_WarnedBlendedWithoutOverlay{ false };
                    if (!s_WarnedBlendedWithoutOverlay.exchange(true, std::memory_order_relaxed))
                    {
                        OLO_CORE_WARN("Renderer3D: an alpha-blended PBR draw on the Deferred path has no "
                                      "ForwardOverlayPass or forward PBR shader to reroute it to. It is written "
                                      "into the G-Buffer with blending applied to the G-Buffer channels and "
                                      "shades black (issue #1404). Warned once.");
                    }
                }
                return false;
            case OloEngine::DeferredForwardOverlayRoute::None:
                return false;
        }
        return false;
    }
} // namespace

namespace OloEngine
{
    namespace
    {
        // Whether the depth buffer can hide a draw of `material`. A see-through debug
        // draw switches the test off whatever its material says.
        [[nodiscard]] bool IsDepthTested(const Material& material)
        {
            return !Renderer3DDetail::t_DebugDraw.Active && material.GetFlag(MaterialFlag::DepthTest);
        }

        // World-space slack a morph target set can add to a mesh's rest-pose bounds.
        //
        // Culling an animated mesh has always padded the rest-pose sphere by a blanket
        // 2x for skinning. Morph deformation is a SECOND source of motion the rest
        // bounds know nothing about, and it is one the CPU morph pass bakes straight
        // into the vertex buffer without recomputing bounds — so a strongly displaced
        // expression can leave the sphere entirely and pop out of frame at the screen
        // edge. MorphTargetSet::GetMaxDisplacement is the conservative object-space
        // bound (weights are clamped to [0,1] and combine additively, so no vertex can
        // move further than the sum of the per-target maxima); this converts it to
        // world space with the same MaxStretch BoundingSphere::Transform uses, so
        // the two agree about what "scale" means (#1227).
        [[nodiscard]] f32 MorphBoundsSlack(const Ref<Mesh>& mesh, const glm::mat4& modelMatrix)
        {
            if (!mesh)
                return 0.0f;
            // By value: Mesh::GetMeshSource() returns a Ref by value.
            const Ref<MeshSource> source = mesh->GetMeshSource();
            if (!source || !source->HasMorphTargets())
                return 0.0f;

            const f32 displacement = source->GetMorphTargets()->GetMaxDisplacement();
            if (!std::isfinite(displacement) || displacement <= 0.0f)
                return 0.0f;

            const f32 slack = displacement * MaxStretch(modelMatrix);
            return std::isfinite(slack) ? slack : 0.0f;
        }
    } // namespace

    namespace
    {
        // Stable per-draw debug label for frame capture / olo_perf_capture_frame:
        // the submesh's node (or mesh) name. Returns a pointer into the
        // MeshSource's own strings — valid for the mesh's lifetime, which spans
        // the frame the packet lives in (PacketMetadata::m_DebugName is a
        // non-owning const char*).
        const char* GetMeshDebugName(const Ref<Mesh>& mesh)
        {
            if (!mesh || !mesh->GetMeshSource())
                return nullptr;

            const auto& submeshes = mesh->GetMeshSource()->GetSubmeshes();
            const u32 submeshIndex = mesh->GetSubmeshIndex();
            if (submeshIndex >= static_cast<u32>(submeshes.Num()))
                return nullptr;

            const Submesh& submesh = submeshes[submeshIndex];
            // UE spells the raw-buffer accessor `*Str`; it always returns a
            // valid null-terminated pointer, and the storage outlives the call
            // because `submesh` is a reference into the MeshSource's array.
            if (!submesh.m_NodeName.IsEmpty())
                return *submesh.m_NodeName;
            if (!submesh.m_MeshName.IsEmpty())
                return *submesh.m_MeshName;
            return nullptr;
        }
    } // namespace

    auto Renderer3D::ValidateDrawMeshResources(const char* context, const RHI::ResourceHandle vertexArray,
                                               const RHI::ResourceHandle shader) -> bool
    {
        if (vertexArray.IsValid() && shader.IsValid())
            return true;

        if (static std::atomic<u64> s_InvalidResourceWarnCount{ 0 }; s_InvalidResourceWarnCount.fetch_add(1, std::memory_order_relaxed) < 1)
        {
            // The handles format as #Index:Generation, which is more useful here
            // than a driver name was: a <null> tells you the producer never
            // minted, a stale one tells you it was retired underneath the draw.
            OLO_CORE_WARN("{}: Dropping draw with invalid resources (VAO={}, Shader={})",
                          context, vertexArray, shader);
        }

        return false;
    }

    bool Renderer3D::IsDeferredCapableShader(const Ref<Shader>& shader)
    {
        if (!shader)
            return false;
        // Primary path: ask the shader itself. `Shader::IsDeferredCapable()`
        // is populated by the backend's reflection pass (for OpenGL, at
        // Reflect() time by scanning the fragment stage's declared outputs
        // for the G-Buffer marker names — see `OpenGLShader::Reflect`).
        // This correctly classifies CUSTOM shaders that weren't loaded via
        // the built-in handle set, as long as they follow the engine's
        // opt-in naming convention (o_GBuffer* / gAlbedo / gNormalRoughAO /
        // gEmissive).
        if (shader->IsDeferredCapable())
            return true;

        // Compatibility shim: some built-in shaders are cached in s_Data
        // and may be queried before their reflection has run (e.g. during
        // engine startup, before the first Bind()/EnsureLinked()). Fall
        // back to identity comparison against the known deferred handle
        // set so those queries don't misclassify a not-yet-reflected shader
        // as forward-only.
        //
        // Built-in shaders can exist without an asset registration. Their
        // object identity is authoritative even when the asset handle is zero.
        // Registered aliases may also match by nonzero AssetHandle; never
        // equate two unrelated unregistered shaders through their zero handles.
        const u64 handle = static_cast<u64>(shader->GetHandle());
        const auto matches = [&shader, handle](const Ref<Shader>& candidate)
        {
            return candidate && (candidate == shader ||
                                 (handle != 0 && static_cast<u64>(candidate->GetHandle()) == handle));
        };
        return matches(s_Data.PBRGBufferShader) || matches(s_Data.PBRGBufferSkinnedShader) ||
               matches(s_Data.SkyboxGBufferShader) || matches(s_Data.LightCubeGBufferShader) ||
               matches(s_Data.InfiniteGridGBufferShader) || matches(s_Data.TerrainGBufferShader) ||
               matches(s_Data.VoxelGBufferShader) || matches(s_Data.VoxelGreedyGBufferShader) ||
               matches(s_Data.FoliageGBufferShader) ||
               matches(s_Data.DecalGBufferShader) || matches(s_Data.DecalGBufferNormalShader) ||
               matches(s_Data.DecalGBufferRMAShader) || matches(s_Data.DecalGBufferEmissiveShader);
    }

    namespace
    {
        // What a LIGHTMAPPED skin draw loses on the deferred path, counted at
        // submission (issues #1242, #1533): RT5 holds the draw's baked
        // irradiance, so neither of the skin lanes that ride it -- the per-pixel
        // thickness in red, the coat's variance kernel in green -- reaches the
        // lighting pass.
        //
        // SkinProfileTable::Resolve and ReportTransmissionFallback are
        // documented thread-safe, which is what makes this callable from a
        // submission worker.
        void ReportSkinDeferredLaneFallbacks(const Material& mat)
        {
            if (mat.GetMaterialKind() != MaterialKind::Skin)
            {
                return;
            }
            const SkinProfileResolution profile = Renderer3D::GetSkinProfileTable().Resolve(mat.GetSkinProfileHandle());
            // BOTH TRANSMITTING VERSIONS (issue #1243 appended the second). The
            // versions are cumulative, so a version-3 profile transmits too --
            // reporting only version 2 would stop counting the conflict the
            // moment an author moved a head forward.
            if (mat.HasAuthoredThickness() && SkinEvaluatesThicknessTransmission(profile.Parameters.EvaluationModel))
            {
                Renderer3D::GetSkinProfileTable().ReportTransmissionFallback(
                    SkinTransmissionFallbackReason::DeferredThicknessLaneUnavailable, mat.GetSkinProfileHandle());
            }
            // The coat is filtered only when there is a coat to filter and a
            // strength to filter it by; without either the lane carries nothing.
            if (SkinEvaluatesOralSurface(profile.Parameters.EvaluationModel) &&
                profile.Parameters.Oral.CoatStrength > 0.0f && profile.Parameters.Specular.NormalVarianceStrength > 0.0f)
            {
                Renderer3D::GetSkinProfileTable().ReportTransmissionFallback(
                    SkinTransmissionFallbackReason::DeferredCoatFilterLaneUnavailable, mat.GetSkinProfileHandle());
            }
        }

        // Stage ONE virtual-mesh part's ray-tracing proxy into the canonical
        // GPU Scene (issue #1144), and count the outcome either way.
        //
        // The material record is resolved through the SAME two calls the
        // classic path makes (Scene.cpp's StageGPUSceneSubmesh), from the same
        // (override, imported) pair the raster material above was resolved
        // from — so the proxy a ray hits shades with the material the raster
        // path drew, and a mesh shared with a classic MeshComponent entity
        // resolves to one shared material record rather than two.
        void StageVirtualProxy(VirtualMeshRegistry& registry, u32 entryIndex, u32 partIndex, AssetHandle meshHandle,
                               const Ref<MeshSource>& meshSource, u32 submeshIndex, u64 stableEntityId,
                               const glm::mat4& modelMatrix, const Material* overrideMaterial,
                               const Material* patchedMaterial, const Material& resolvedMaterial, bool castShadows,
                               VirtualMeshRegistry::SubmissionDiagnostics& diagnostics)
        {
            if (!registry.EnsureProxyGeometry(entryIndex))
            {
                // Counted here rather than inside the registry: the registry
                // has no idea whether anyone wanted to trace this. The GPU
                // Scene category is reported by ExtractGPUSceneVirtualProxy on
                // the paths that reach it; this branch never does, so it
                // reports it itself and the two cannot double-count.
                ++diagnostics.ProxylessParts;
                Renderer3D::ReportUnsupportedGPUScene(GPUSceneUnsupportedCategory::Virtualized);
                return;
            }

            const VirtualMeshRegistry::MeshEntry& entry = registry.GetEntry(entryIndex);
            // The imported material and its slot exactly as the 4-argument key
            // overload derives them, spelled out here because the entity's patch
            // of that material (issue #1533) joins the decision.
            const Material* imported = meshSource ? meshSource->GetImportedMaterialPtrForSubmesh(submeshIndex) : nullptr;
            const u32 slot = (meshSource && submeshIndex < static_cast<u32>(meshSource->GetSubmeshes().Num()))
                                 ? meshSource->GetSubmeshes()[static_cast<i32>(submeshIndex)].m_MaterialIndex
                                 : 0u;
            const GPUSceneMaterialKey materialKey = Renderer3D::ResolveGPUSceneMaterialKey(
                overrideMaterial, patchedMaterial, stableEntityId, meshSource, imported, slot);
            Renderer3D::ExtractGPUSceneMaterial(materialKey, resolvedMaterial);

            // The registry's own caster rule, applied to the proxy so the two
            // agree: an alpha-masked part does not cast a raster shadow either
            // (a cutout leaf would project as a solid quad), and it must not
            // cast a ray-traced one for the same reason.
            const bool proxyCastsShadow = castShadows && resolvedMaterial.GetAlphaMode() != AlphaMode::Mask;
            const bool staged = Renderer3D::ExtractGPUSceneVirtualProxy(
                stableEntityId, partIndex, entry.ProxyVertexBuffer, entry.ProxyIndexBuffer,
                static_cast<u32>(entry.Proxy.Indices.Num()), static_cast<u32>(entry.Proxy.Vertices.Num()),
                modelMatrix, materialKey, proxyCastsShadow);
            if (staged)
            {
                ++diagnostics.ProxyParts;
            }
            else
            {
                ++diagnostics.ProxylessParts;
            }

            // An emissive virtual mesh is hit by rays and shades correctly, but
            // the path tracer's next-event estimation will not sample it as an
            // area light — the emissive table gathers triangles from a
            // MeshSource submesh, and those are the full-resolution triangles,
            // not the proxy the TLAS holds. Warn once per mesh: this is a
            // permanent property of the asset and this runs per instance per
            // frame.
            const glm::vec3 emissive(resolvedMaterial.GetEmissiveFactor());
            if (std::max({ emissive.x, emissive.y, emissive.z }) > 0.0f)
            {
                static std::unordered_set<u64> s_WarnedEmissiveVirtualMeshes;
                if (s_WarnedEmissiveVirtualMeshes.insert(static_cast<u64>(meshHandle)).second)
                {
                    OLO_CORE_WARN_TAG("Renderer3D",
                                      "virtual mesh {:x} has an EMISSIVE material. Its ray-tracing proxy is in the "
                                      "TLAS, so rays hit it and it shades correctly, but the path tracer's "
                                      "area-light table does not gather virtual geometry (issue #1144) — it will "
                                      "not be sampled by next-event estimation. Warned once per mesh.",
                                      static_cast<u64>(meshHandle));
                }
            }
        }
    } // namespace

    bool Renderer3D::SubmitVirtualMesh(AssetHandle meshHandle, const Ref<MeshSource>& meshSource,
                                       const glm::mat4& modelMatrix, const Material* overrideMaterial,
                                       const Material& defaultMaterial, i32 entityID, u64 stableEntityId,
                                       f32 errorThresholdPixels, bool castShadows,
                                       const glm::vec4& lightmapScaleOffset,
                                       std::span<const glm::mat4> boneMatrices,
                                       std::span<const glm::mat4> prevBoneMatrices,
                                       const MaterialOverrideCache* materialPatches)
    {
        OLO_PROFILE_FUNCTION();

        if (static_cast<u64>(meshHandle) == 0 || !meshSource)
        {
            return false;
        }

        auto& registry = VirtualMeshRegistry::Get();
        if (!registry.IsRegistered(meshHandle) && !registry.RegisterMeshSource(meshHandle, *meshSource))
        {
            return false; // unsupported source — warned once at registration
        }

        VirtualMeshRegistry::MeshParts const parts = registry.FindParts(meshHandle);
        if (!parts.Valid)
        {
            return false;
        }

        VirtualMeshSubmission submission;
        submission.Mesh = meshHandle;
        submission.Transform = modelMatrix;
        submission.EntityID = entityID;
        if (!std::isfinite(errorThresholdPixels))
        {
            errorThresholdPixels = 1.0f;
        }
        submission.ErrorThresholdPixels = std::clamp(errorThresholdPixels, 0.05f, 64.0f);
        submission.CastShadows = castShadows;

        // Bone palette (issue #1150), and ONLY when this mesh's cooked DAG
        // actually carries the skin bindings the shaders would read — the same
        // cook-vs-runtime disagreement the lightmap region below guards against,
        // with a sharper failure: publishing a palette for a rigid cook would
        // deform the cull's BOUNDS while the vertices stayed in the rest pose,
        // i.e. geometry culled against a volume it is not in. The registry warns
        // once per mesh when it sees that, so the drop is not silent.
        if (!boneMatrices.empty() && registry.MeshIsSkinned(meshHandle))
        {
            submission.BoneMatrices.Append(boneMatrices.data(), static_cast<i32>(boneMatrices.size()));
            submission.PrevBoneMatrices.Append(prevBoneMatrices.data(), static_cast<i32>(prevBoneMatrices.size()));
        }
        else if (!boneMatrices.empty())
        {
            // A skeleton posed this entity and NO part of its cooked DAG carries
            // a skin binding: the cook predates issue #1150. The mesh renders in
            // its rest pose, which is a character standing in a T-pose while its
            // skeleton animates — obviously wrong on screen, but with nothing
            // anywhere to say why.
            //
            // Warn-once per mesh: the condition is permanent until the DAG is
            // re-cooked and this runs per instance per frame, so an unmemoized
            // warning fills OloEngine.log at frame rate and buries every other
            // diagnostic — the same failure the lightmap warning below avoids.
            static std::unordered_set<u64> s_WarnedRigidCookSkinnedMeshes;
            if (s_WarnedRigidCookSkinnedMeshes.insert(static_cast<u64>(meshHandle)).second)
            {
                OLO_CORE_WARN_TAG("Renderer3D",
                                  "virtual mesh {:x} is submitted with a bone palette but no part of its cooked "
                                  "cluster DAG carries a skinning payload — it renders in its REST POSE through the "
                                  "virtual path. The cook predates issue #1150; re-cook it (touch the source, or "
                                  "delete its .omesh cache entry). Warned once per asset.",
                                  static_cast<u64>(meshHandle));
            }
        }

        // Baked lightmap region (issue #867), but ONLY when this mesh's cooked
        // DAG actually carries the uv2 stream the shader would read.
        //
        // The two can genuinely disagree: the cluster DAG is cooked when the
        // mesh is first registered, while the unwrap that creates uv2 happens
        // at bake time. A cook that predates its unwrap leaves a valid-looking
        // region pointing into an arena tail that holds some other mesh's
        // charts — a wrong-address read that renders as a plausible patch of
        // light rather than as anything obviously broken. Dropping the region
        // instead degrades to "no baked GI", which is loud in a comparison and
        // silent in a frame, and is the only safe direction.
        if (registry.MeshHasLightmapUVs(meshHandle))
        {
            submission.LightmapScaleOffset = lightmapScaleOffset;
        }
        else if (lightmapScaleOffset.x > 0.0f)
        {
            // Warn-once per mesh: this condition is PERMANENT until the DAG is
            // re-cooked, and this runs per instance per frame — an unmemoized
            // warning here fills OloEngine.log at frame rate and buries every
            // other diagnostic, which is the failure the same pattern in
            // Scene.cpp's virtual loop already exists to avoid.
            static std::unordered_set<u64> s_WarnedUncookedLightmapMeshes;
            if (s_WarnedUncookedLightmapMeshes.insert(static_cast<u64>(meshHandle)).second)
            {
                OLO_CORE_WARN_TAG("Renderer3D",
                                  "virtual mesh {:x} has a baked lightmap region but its cooked cluster DAG "
                                  "carries no UV2 stream — the cook predates the bake's unwrap, so this mesh "
                                  "falls back to probes/IBL. Re-bake the scene to re-cook it.",
                                  static_cast<u64>(meshHandle));
            }
        }

        // Ray-tracing proxy coverage is counted PER PART, beside the rest of the
        // virtual-geometry submission diagnostics, so "N of M virtual parts are
        // in the TLAS" is answerable from one place (issue #1144).
        //
        // Skipped WHOLE when nobody is extracting, the rule ExtractGPUSceneMesh
        // applies, and when nothing traces rays, because only rays read a proxy
        // (#2167). Staging and counting are one decision here: counting a part
        // as proxyless on such a frame would report a fault where there is only
        // an idle frame.
        auto& vgDiagnostics = registry.GetMutableSubmissionDiagnostics();
        const bool stageProxies = WantsRayTracingRecords();

        // One material slot per part. Precedence: an explicit MaterialComponent overrides
        // everything, else the entity's patch of the submesh's imported material (issue
        // #1533), else the material the SUBMESH was imported with (so a multi-material
        // mesh like Sponza shades each part correctly), else the caller's default.
        submission.MaterialDataIndices.Reserve(parts.Count);
        submission.PartDrawLinks.Reserve(parts.Count);
        submission.PartAlphaMasked.Reserve(parts.Count);
        submission.PartTwoSided.Reserve(parts.Count);
        for (u32 partIndex = 0; partIndex < parts.Count; ++partIndex)
        {
            const auto& entry = registry.GetEntry(parts.FirstEntry + partIndex);

            // One (override, patched, imported) triple feeds both the draw's
            // material and the proxy's record key below.
            const Material* imported = meshSource->GetImportedMaterialPtrForSubmesh(entry.SubmeshIndex);
            const Material* patched = ResolveMaterialPatch(materialPatches, imported);
            const Material& resolved = ResolveSubmeshMaterial(overrideMaterial, patched, imported, defaultMaterial);
            const Material* material = &resolved;

            PODMaterialData const materialData = CreatePODMaterialDataForMaterial(*material, RHI::NullResource);
            submission.MaterialDataIndices.Add(FrameDataBufferManager::Get().AllocateMaterialData(materialData));

            // Anything that is not fully opaque needs the cutout/blend test, which only the
            // hardware fragment shader can run — flag it so the cull keeps it off the compute
            // rasterizer (VirtualInstanceGpuRecord::kFlagAlphaMasked).
            submission.PartAlphaMasked.Add(material->GetAlphaMode() != AlphaMode::Opaque ? 1u : 0u);

            // Two-sided geometry (foliage sheets) must not be backface-culled — the classic
            // path does the same in Renderer3DDrawHelpers::BuildRenderState.
            submission.PartTwoSided.Add(material->GetFlag(MaterialFlag::TwoSided) ? 1u : 0u);

            const auto geometry = GPUSceneRasterGeometry::VirtualTriangles(
                static_cast<u64>(meshHandle), entry.SubmeshIndex, entry.SourceTriangleCount);
            submission.PartDrawLinks.Add(entry.Valid && material->GetAlphaMode() != AlphaMode::Blend
                                             ? ExtractGPUSceneRasterGeometry(stableEntityId, geometry, modelMatrix)
                                             : GPUSceneDrawLinkNone);

            if (stageProxies)
            {
                // AlphaMode::Blend is the one part kind the virtual raster path
                // REFUSES: VirtualMeshRegistry::PrepareFrame skips it, because
                // the deferred G-Buffer has nowhere to put a blended fragment
                // and drawing it opaque is worse than not drawing it. Staging a
                // proxy for it anyway would put geometry in the TLAS that is on
                // no screen — an invisible caster, which is precisely the
                // failure the Scene loop's Forward/Forward+ gate exists to
                // prevent. It is counted and reported like any other part that
                // could not be represented.
                //
                // The predicate is the same one PrepareFrame applies, read off
                // the SAME resolved Material rather than off the round-tripped
                // PODMaterialData copy. If one of them ever moves, the other
                // has to move with it or a Blend part is traced without being
                // drawn again.
                //
                // A SKINNED part is refused for a different reason and with the
                // same outcome (issue #1150). The proxy is the DAG's coarsest
                // cut baked once at registration — it is fixed geometry, which
                // is exactly why it can be built once and never refitted. A
                // deforming mesh has no fixed geometry, so the proxy would be
                // the REST POSE: a T-posed character casting ray-traced shadows
                // and appearing in reflections while the raster path draws it
                // mid-stride. Wrong geometry in the TLAS is worse than none,
                // because none is counted and this would not be.
                //
                // It leaves skinned virtual geometry outside the TLAS, which is
                // where every other skinned mesh already is — though for a
                // different reason since #1228. A classic skinned mesh now DOES
                // reach the canonical GPU Scene; RayTracingScene::Classify
                // refuses it there, on this same argument, because its record
                // describes a rest surface and no deformed one exists yet.
                // #1144 is the issue that owns closing this for virtual
                // geometry; #1229 owns it for classic meshes.
                if (material->GetAlphaMode() == AlphaMode::Blend || submission.IsSkinned())
                {
                    ++vgDiagnostics.ProxylessParts;
                    ReportUnsupportedGPUScene(GPUSceneUnsupportedCategory::Virtualized);
                }
                else
                {
                    StageVirtualProxy(registry, parts.FirstEntry + partIndex, partIndex, meshHandle, meshSource,
                                      entry.SubmeshIndex, stableEntityId, modelMatrix, overrideMaterial, patched,
                                      *material, castShadows, vgDiagnostics);
                }
            }
        }

        registry.Submit(submission);
        return true;
    }

    auto Renderer3D::CreatePODMaterialDataForMaterial(const Material& material, RHI::ResourceHandle shaderRendererID) -> PODMaterialData
    {
        PODMaterialData data{};
        data.shaderRendererID = shaderRendererID;

        // PBR material properties.
        data.baseColorFactor = material.GetBaseColorFactor();
        data.emissiveFactor = material.GetEmissiveFactor();
        data.metallicFactor = material.GetMetallicFactor();
        data.roughnessFactor = material.GetRoughnessFactor();
        data.normalScale = material.GetNormalScale();
        data.occlusionStrength = material.GetOcclusionStrength();
        data.enableIBL = material.IsIBLEnabled();
        data.alphaMode = std::to_underlying(material.GetAlphaMode());
        data.alphaCutoff = material.GetAlphaCutoff();
        data.wetSurface = std::to_underlying(material.GetWetSurface());

        // Material kind + skin profile (issue #1231). The KIND is the material's
        // own field; the PROFILE is RESOLVED here, once per submission, into the
        // small slot the G-Buffer can name per pixel plus the parameters this
        // pass needs — so nothing downstream of submission touches the asset
        // manager, and a missing or unloadable profile is reported and counted
        // at exactly one site (SkinProfileTable::Resolve) rather than becoming a
        // silent neutral default in the shader.
        //
        // Non-skin materials do not consult the table at all: they keep
        // kSkinProfileSlotNone and a neutral tint, so their uploaded bytes are
        // identical to what they were before this feature existed.
        data.materialKind = std::to_underlying(material.GetMaterialKind());
        if (material.GetMaterialKind() == MaterialKind::Skin)
        {
            const SkinProfileResolution profile = Renderer3D::GetSkinProfileTable().Resolve(material.GetSkinProfileHandle());
            data.skinProfileSlot = profile.Slot;
            data.skinSpecularTint = profile.Parameters.SpecularTint;
            data.skinEvaluationModel = std::to_underlying(profile.Parameters.EvaluationModel);

            // THIN-REGION TRANSMISSION (issue #1242). The lanes are packed
            // here, once per submission, for the same reason the tint is
            // resolved here: the Burley albedo fit behind
            // SkinTransmissionScalingLane is a physical decision, and
            // Renderer/SkinTransmission.h's opening rule puts those on the
            // CPU where a test can look at them.
            //
            // ONLY AT TRANSPORT VERSION 2, and the branch is here rather
            // than only in the shader so a version-1 profile does not even
            // upload a lobe. A version this code has no arm for leaves the
            // lanes zero, which shades as no transmission.
            // THE LAYERED SURFACE RESPONSE (issue #1243). Packed here for
            // the reason the transmission lanes are: the deferred path's
            // per-frame table packs the SAME lane with the SAME function,
            // so the two cannot disagree about the order of its four
            // numbers.
            //
            // ONLY AT TRANSPORT VERSION 3, and the branch is here rather
            // than only in the shader so a version-2 profile does not even
            // upload a lobe. A version this code has no arm for leaves the
            // lane zero, which shades as one lobe and no filtering.
            if (SkinEvaluatesLayeredSpecular(profile.Parameters.EvaluationModel))
            {
                data.skinSpecularLane = SkinSpecularLane(profile.Parameters);
                // The expression half. `GetSkinExpressionDetail()` was set
                // by the scene's mesh submission (skinned and morph-only
                // alike) from the entity's APPLIED morph weights and is 0
                // for every mesh without morph targets and every head at a
                // neutral expression, so this reduces to the
                // profile's base gain wherever no face is emoting.
                data.skinDetailStrength =
                    SkinDetailStrength(profile.Parameters.Specular, material.GetSkinExpressionDetail());
            }

            // THE ORAL SURFACE (issue #1245). Packed here for the reason
            // every lane above it is: the deferred path's per-frame table
            // packs the SAME lane with the SAME function, and the IOR ->
            // F0 conversion inside SkinOralLane is a physical decision that
            // Renderer/SkinOralSurface.h's opening rule keeps on the CPU.
            //
            // ONLY AT TRANSPORT VERSION 4, so a version-3 profile does not
            // even upload a coat. A version this code has no arm for leaves
            // the lane zero, which shades as dry with the transmitted term
            // exactly as #1242 shipped it.
            if (SkinEvaluatesOralSurface(profile.Parameters.EvaluationModel))
                data.skinOralLane = SkinOralLane(profile.Parameters);

            // THE EYE (issue #1244). Packed here for the reason every lane
            // above it is, with one difference worth naming: there is no
            // deferred table to keep in step, because the ocular terms
            // resolve in the MATERIAL stage on all three paths. So this is
            // the only site that packs them, and the "two tables could
            // disagree" hazard the comments above guard against does not
            // exist for these three.
            //
            // ONLY AT TRANSPORT VERSION 5, so a version-4 profile does not
            // even upload an eye. A version this code has no arm for leaves
            // the lanes zero, whose master component is zero, which shades
            // as version-4 skin.
            //
            // ALL FOUR OR NONE. They are packed together and gated once,
            // because a cornea lane without its iris lane is an eye whose
            // refraction lands on a disc of radius zero — a division this
            // code refuses and a frame nobody would be able to read.
            if (SkinEvaluatesOcularSurface(profile.Parameters.EvaluationModel))
            {
                data.skinOcularCorneaLane = SkinOcularCorneaLane(profile.Parameters);
                data.skinOcularIrisLane = SkinOcularIrisLane(profile.Parameters);
                data.skinOcularResponseLane = SkinOcularResponseLane(profile.Parameters);
                data.skinOcularTintLane = SkinOcularTintLane(profile.Parameters);
            }

            // TRANSMISSION IS TESTED WITH `>=`-IN-SPIRIT AND SPELLED OUT,
            // because the versions are CUMULATIVE: version 3 is "everything
            // version 2 does, plus the layered specular", so a version-3
            // profile must still transmit. Testing only for version 2 here
            // would have made moving a profile to version 3 silently turn
            // transmission OFF while turning the lobes on — a head that
            // gains a sheen and loses its backlit ears in one authoring
            // click, which reads as "the new feature broke transmission".
            // The same trap #1242 documented one version earlier, in
            // oloSkinDiffusionOutput.
            if (SkinEvaluatesThicknessTransmission(profile.Parameters.EvaluationModel))
            {
                data.skinTransmitScatter = SkinTransmissionScatterLane(profile.Parameters);
                data.skinTransmitScaling = SkinTransmissionScalingLane(profile.Parameters);
                // The metres -> millimetres conversion, done HERE and not in
                // GLSL. It is the one number this feature is most likely to
                // get wrong, and a unit slip in a shader is a thing no test
                // can reach (Renderer/SkinTransmission.h, opening rule).
                data.skinThicknessBaseMM =
                    SkinThicknessBaseMM(material.GetThicknessFactor(), profile.Parameters.ThicknessScale);

                // THE TWO AUTHORING FAULTS, COUNTED AND LOGGED HERE — the
                // only place that can see them, because it is the only place
                // that has the material AND the resolved profile together.
                // Neither is silently absorbed (CLAUDE.md house rule): a head
                // that quietly stopped transmitting looks exactly like a head
                // that never should have.
                if (!material.HasAuthoredThickness())
                {
                    // No thicknessFactor, so nothing for a map to modulate.
                    // The conservative fallback is NO transmission — see
                    // SkinTransmittance for why the other reading of a zero
                    // thickness is the uniformly emissive head.
                    Renderer3D::GetSkinProfileTable().ReportTransmissionFallback(
                        SkinTransmissionFallbackReason::NoThickness, material.GetSkinProfileHandle());
                }
                if (material.IsTransmissive())
                {
                    // KHR_materials_transmission AND skin transport on one
                    // surface is two transmission closures over the same
                    // energy — the double-count the issue's third criterion
                    // forbids, arriving by the authoring path rather than by
                    // the maths. Skin's term wins because that is what the
                    // material kind asked for; the author is told which one
                    // was dropped.
                    Renderer3D::GetSkinProfileTable().ReportTransmissionFallback(
                        SkinTransmissionFallbackReason::RefractiveTransmissionConflict,
                        material.GetSkinProfileHandle());
                }
            }
        }

        // Physical transmission / IOR / volume (issue #970). GetAttenuationSigma
        // does the -log(colour)/distance derivation here, once per submission,
        // so the +infinity default distance never reaches the UBO or GLSL.
        data.transmissionFactor = material.GetTransmissionFactor();
        data.ior = material.GetIOR();
        data.thicknessFactor = material.GetThicknessFactor();
        data.attenuationSigma = material.GetAttenuationSigma();

        // PBR texture renderer IDs, and which maps have a mip chain to filter.
        const auto setMap = [&data](RHI::ResourceHandle& id, const Ref<Texture2D>& texture, MaterialMap bit)
        {
            id = texture ? texture->GetRHIHandle() : RHI::NullResource;
            if (texture && texture->GetMipLevelCount() > 1u)
                data.mippedMaps |= bit;
        };
        setMap(data.albedoMapID, material.GetAlbedoMap(), MaterialMapAlbedo);
        setMap(data.metallicRoughnessMapID, material.GetMetallicRoughnessMap(), MaterialMapMetallicRoughness);
        setMap(data.normalMapID, material.GetNormalMap(), MaterialMapNormal);
        setMap(data.aoMapID, material.GetAOMap(), MaterialMapOcclusion);
        setMap(data.emissiveMapID, material.GetEmissiveMap(), MaterialMapEmissive);
        // The thickness map (issue #1242). Carried for EVERY material kind, not
        // only skin: it is KHR_materials_volume data that a material owns, and
        // gating the upload on the kind would mean a material switched to Skin in
        // the editor sampled nothing until the next resubmission.
        setMap(data.thicknessMapID, material.GetThicknessMap(), MaterialMapThickness);
        data.environmentMapID = material.GetEnvironmentMap() ? material.GetEnvironmentMap()->GetRHIHandle() : RHI::NullResource;
        data.irradianceMapID = material.GetIrradianceMap() ? material.GetIrradianceMap()->GetRHIHandle() : RHI::NullResource;
        data.prefilterMapID = material.GetPrefilterMap() ? material.GetPrefilterMap()->GetRHIHandle() : RHI::NullResource;
        data.brdfLutMapID = material.GetBRDFLutMap() ? material.GetBRDFLutMap()->GetRHIHandle() : RHI::NullResource;

        // Fall back to global IBL when the material has no IBL configured.
        if (!data.irradianceMapID.IsValid() && Renderer3D::GetGlobalIrradianceMapHandle().IsValid())
        {
            data.irradianceMapID = Renderer3D::GetGlobalIrradianceMapHandle();
            data.prefilterMapID = Renderer3D::GetGlobalPrefilterMapHandle();
            data.brdfLutMapID = Renderer3D::GetGlobalBRDFLutMapHandle();
            if (!data.environmentMapID.IsValid())
                data.environmentMapID = Renderer3D::GetGlobalEnvironmentMapHandle();
            data.enableIBL = true;
            data.iblIntensity = Renderer3D::GetGlobalIBLIntensity();
        }

        return data;
    }

    MeshDrawSelection Renderer3D::SelectMeshDraw(const Ref<Mesh>& mesh, const glm::mat4& modelMatrix, bool isStatic,
                                                 const LODGroup* lodGroup)
    {
        // LOD selection comes first, so the draw is culled on the geometry it will
        // actually draw (#1933): an authored proxy level can reach outside the base
        // mesh's bounds, and culled on the base it would vanish at the frustum edge.
        // s_Data.View.LODView is built from the CULLING camera, not the render camera
        // (issue #726): LOD is part of the cut, so a frozen frame must keep the LOD
        // levels it was frozen with. Flying the observer closer would otherwise swap
        // in a finer mesh and the picture would stop being the one the culling
        // camera produced.
        MeshDrawSelection selection;
        selection.LOD = SelectLODMesh(mesh, modelMatrix, s_Data.View.LODView, lodGroup, selection.Drawn);
        if (selection.LOD.CoveredByProxy)
        {
            // Submesh 0's draw carries this entity's proxy level (#1933): this
            // draw draws nothing and is no object at any level.
            selection.Result = MeshDrawSelection::Outcome::CoveredByProxy;
        }
        else if (s_Data.FrustumCullingEnabled && (isStatic || s_Data.DynamicCullingEnabled) && selection.Drawn &&
                 !IsVisibleInFrustum(selection.Drawn, modelMatrix))
        {
            selection.Result = MeshDrawSelection::Outcome::Culled;
        }
        return selection;
    }

    void Renderer3D::ResolveMeshOcclusion(MeshDrawSelection& selection, const Material& material,
                                          const glm::mat4& modelMatrix, i32 entityID)
    {
        // Temporal occlusion culling: skip objects whose box was hidden when it was
        // last tested, and queue boxes for the next test. The rule is
        // ResolveOcclusion (OcclusionState.h). Off while the culling camera is
        // frozen, like the Hi-Z cull: the queries test the RENDER camera's depth.
        // A draw without a depth test shows through whatever hides its box.
        if (!s_Data.OcclusionCullingEnabled || IsForceDisableCulling() || IsCullingCameraFrozen() || entityID < 0 ||
            selection.Result != MeshDrawSelection::Outcome::Draw || !selection.Drawn || !IsDepthTested(material))
        {
            return;
        }

        // The query is the ENTITY's, shared by every submesh draw. Each draw adds
        // the whole selected level: its whole mesh source, which for an authored
        // proxy is the proxy (#1933). The meshes of a Model can each have a source
        // of their own, and the culler merges their boxes.
        const BoundingBox bounds = OcclusionCuller::BoundsOf(*selection.Drawn, modelMatrix);

        // A draw whose own box holds the viewer is drawn untested and stays out of
        // the entity's box, so that its other meshes can still be tested. The merged
        // box is checked again when it is complete (OcclusionCuller::CloseQueue).
        const BoundingBox& viewer = OcclusionCuller::GetInstance().GetViewer();
        if (!CanTestOcclusion(PadForOcclusionTest(bounds), viewer))
            return;

        auto& states = OcclusionStateManager::GetInstance();
        OcclusionState& state = states.GetOrCreate(static_cast<u64>(entityID));
        if (state.QueryIndex == std::numeric_limits<u32>::max())
            state.QueryIndex = states.AllocateQueryIndex();
        if (state.QueryIndex == std::numeric_limits<u32>::max())
            return; // more objects than queries: this one is always drawn

        const OcclusionQueryState& query = OcclusionQueryPool::GetInstance().GetQuery(state.QueryIndex);
        const OcclusionVerdict verdict = ResolveOcclusion(state, states.GetCurrentFrame(), query, bounds, viewer);
        if (verdict.QueueTest)
            OcclusionCuller::GetInstance().QueueBoundingBox(state.QueryIndex, bounds);
        if (verdict.Culled)
            selection.Result = MeshDrawSelection::Outcome::Culled;
        else if (verdict.GateOnGPU)
            selection.OcclusionQueryIndex = state.QueryIndex;
    }

    void Renderer3D::CountMeshSelection(const MeshDrawSelection& selection)
    {
        auto& stats = s_Data.Frame.Stats;
        ++stats.TotalMeshes;
        if (selection.Result == MeshDrawSelection::Outcome::Culled)
            ++stats.CulledMeshes;

        // LOD statistics, for the draws that survived culling.
        if (selection.Result != MeshDrawSelection::Outcome::Draw || selection.LOD.SelectedLODIndex < 0)
            return;
        if (selection.LOD.SelectedLODIndex >= stats.ObjectsPerLODLevel.Num())
            stats.ObjectsPerLODLevel.SetNumZeroed(static_cast<i64>(selection.LOD.SelectedLODIndex + 1));
        ++stats.ObjectsPerLODLevel[selection.LOD.SelectedLODIndex];
        if (selection.LOD.Switched)
            ++stats.LODSwitches;
    }

    Renderer3D::MeshDrawMaterial Renderer3D::ResolveMeshDrawMaterial(const Material& material)
    {
        MeshDrawMaterial draw;

        Ref<Shader> shaderToUse;
        // Deferred mode demands that every ScenePass draw write the full
        // G-Buffer layout (Albedo/Metallic, Normal/Roughness/AO, Emissive/
        // Flags, Velocity, EntityID, BakedGI). A material whose shader
        // override is forward-only
        // would instead write the forward outputs (o_Color / o_EntityID
        // / o_ViewNormal / o_Velocity), which alias onto the G-Buffer slots
        // and corrupt lighting for every subsequent pixel.
        //
        // Until a Lighting3D_GBuffer variant lands, reroute such draws to the
        // ForwardOverlayPass — which binds the scene framebuffer (matching
        // MRT layout) and runs *after* DeferredLightingPass composites the
        // G-Buffer, so the forward-only surface shades itself and blits over the
        // lit deferred image unscathed. Mirrors the same pattern DrawSkybox
        // uses for the skybox-on-deferred fallback.
        //
        // A see-through debug draw (DrawLine / DrawSphere, #1533) goes to the
        // late DebugOverlayPass on every path, after every scene-colour writer:
        // drawn in ScenePass (or ForwardOverlayPass on Deferred) it came before
        // the foliage, the fur and the water, which painted over it. Shaded by
        // the forward PBR program, since that pass binds the scene framebuffer.
        const auto& debugDraw = Renderer3DDetail::t_DebugDraw;
        draw.DebugDraw = debugDraw.Active;
        const bool deferred = s_Data.Settings.Path == RenderingPath::Deferred;
        if (debugDraw.Active && s_Data.Pipeline->RenderStreamPasses.DebugOverlay && s_Data.PBRShader)
        {
            shaderToUse = s_Data.PBRShader;
            draw.Stream = RenderStreamType::DebugOverlay;
        }
        else if (material.GetShader())
        {
            shaderToUse = material.GetShader();
            // Forward-only override on the Deferred path would alias its
            // output locations onto G-Buffer slots. Reroute to
            // ForwardOverlayPass so the override gets the forward FB layout
            // it was authored against.
            if (deferred && s_Data.Pipeline->RenderStreamPasses.ForwardOverlay && !IsDeferredCapableShader(shaderToUse))
                draw.Stream = RenderStreamType::ForwardOverlay;
        }
        else
        {
            // Transmission (issue #970) and alpha blending (issue #1404) have no
            // G-Buffer representation — see ShouldRerouteToForwardOverlay at the
            // top of this file.
            const bool hasForwardOverlay = s_Data.Pipeline->RenderStreamPasses.ForwardOverlay != nullptr;
            // A see-through debug draw with no DebugOverlayPass to take it (a
            // pipeline built without one) keeps the old route on Deferred — see
            // Renderer3DDetail::DebugDrawRequest.
            const bool debugOverlay = deferred && debugDraw.Active && hasForwardOverlay && s_Data.PBRShader;
            if (debugOverlay || ShouldRerouteToForwardOverlay(material, deferred, hasForwardOverlay, s_Data.PBRShader))
            {
                shaderToUse = s_Data.PBRShader;
                draw.Stream = RenderStreamType::ForwardOverlay;
            }
            // On Forward / Forward+, FoliagePass runs after ScenePass. Only meshes
            // that explicitly opt in via MaterialFlag::DrawAfterFoliage (e.g.
            // placement previews, #2287) route into DebugOverlayPass (after
            // FoliagePass); every other transparent mesh keeps its ScenePass route.
            // Route PBR default shader to the G-Buffer write variant when the
            // deferred path is active. Material overrides still win. (Terrain,
            // voxels and foliage are not routed here: they pick their own
            // *_GBuffer variants in Renderer3DUtilityDraws.cpp and
            // Renderer3DSpecializedDraws.cpp.)
            else if (deferred && s_Data.PBRGBufferShader)
                shaderToUse = s_Data.PBRGBufferShader;
            else if (ShouldRouteAfterFoliageOverlay({
                         .Deferred = deferred,
                         .Blended = material.GetFlag(MaterialFlag::Blend),
                         .DrawAfterFoliage = material.GetFlag(MaterialFlag::DrawAfterFoliage),
                         .HasDebugOverlayPass = s_Data.Pipeline->RenderStreamPasses.DebugOverlay != nullptr,
                         .HasForwardShader = static_cast<bool>(s_Data.PBRShader),
                     }))
            {
                shaderToUse = s_Data.PBRShader;
                draw.Stream = RenderStreamType::DebugOverlay;
            }
            else
                shaderToUse = s_Data.PBRShader;
        }

        if (!shaderToUse)
        {
            OLO_CORE_ERROR("Renderer3D::DrawMesh: No shader available!");
            return draw;
        }

        draw.ShaderID = shaderToUse->GetRHIHandle();
        draw.ShaderHandle = shaderToUse->GetHandle();
        draw.MaterialID = ComputeMaterialID(material);
        draw.Blended = material.GetFlag(MaterialFlag::Blend);
        // Material data via table.
        draw.MaterialDataIndex = FrameDataBufferManager::Get().AllocateMaterialData(
            CreatePODMaterialDataForMaterial(material, draw.ShaderID));

        PODRenderState state = CreatePODRenderStateForMaterial(material, false);
        // A see-through debug draw is always visible through geometry, writes
        // colour attachment 0 only (no entity ID, no view normal) and is
        // two-sided when the mesh needs it. BuildMeshPacket sorts it after all
        // 3D geometry.
        if (debugDraw.Active)
        {
            state.depthTestEnabled = false;
            // The attachments it may write depend on the target it LANDS in.
            // The scene framebuffer (Forward, or Deferred through an overlay
            // stream) is colour (0), entity ID (1), view normals (2): write
            // colour, leave picking and AO alone. The G-Buffer — only reached on
            // Deferred when no ForwardOverlayPass exists — is albedo (0), normal
            // (1), emissive + material flags (2), velocity (3), entity ID (4),
            // baked GI (5); there 0x01 wrote the albedo alone and the pixel kept
            // the emissive and flags of whatever was behind it (#1457), so it
            // writes the lanes the draw is SHADED from and still skips velocity
            // and entity ID.
            constexpr u8 kSceneColourOnly = 0x01;
            constexpr u8 kGBufferSurfaceLanes = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 5);
            const bool intoGBuffer = deferred && draw.Stream == RenderStreamType::Geometry;
            state.colorAttachmentWriteMask = intoGBuffer ? kGBufferSurfaceLanes : kSceneColourOnly;
            if (debugDraw.TwoSided)
                state.cullingEnabled = false;
        }
        draw.RenderStateIndex = FrameDataBufferManager::Get().AllocateRenderState(state);
        if (state.cullingEnabled)
            state.cullFace = CreatePODRenderStateForMaterial(material, true).cullFace;
        draw.MirroredRenderStateIndex = FrameDataBufferManager::Get().AllocateRenderState(state);

        // Even opaque sections are order dependent without a depth test.
        draw.FarFieldEligible = draw.Stream == RenderStreamType::Geometry &&
                                material.GetAlphaMode() == AlphaMode::Opaque && !draw.Blended &&
                                material.GetTransmissionFactor() <= 0.0f && IsDepthTested(material) &&
                                (shaderToUse == s_Data.PBRMultiLightShader || shaderToUse == s_Data.PBRGBufferShader);
        draw.Valid = true;
        return draw;
    }

    CommandPacket* Renderer3D::BuildMeshPacket(const MeshDrawSelection& selection, const MeshDrawMaterial& material,
                                               const glm::mat4& modelMatrix, bool isStatic, i32 entityID,
                                               u32 gpuSceneDrawLink, CommandAllocator* allocator)
    {
        const Ref<Mesh>& meshToUse = selection.Drawn;
        if (!meshToUse || !meshToUse->GetVertexArray())
        {
            OLO_CORE_ERROR("Renderer3D::DrawMesh: Invalid mesh or vertex array!");
            return nullptr;
        }
        const RHI::ResourceHandle vertexArrayID = meshToUse->GetVertexArray()->GetRHIHandle();
        if (!material.Valid || !ValidateDrawMeshResources("Renderer3D::DrawMesh", vertexArrayID, material.ShaderID))
            return nullptr;

        // Create POD command using asset handles and renderer IDs.
        CommandPacket* packet = allocator ? allocator->AllocatePacketWithCommand<DrawMeshCommand>(PacketMetadata{})
                                          : CreateRenderStreamDrawCall<DrawMeshCommand>(material.Stream);
        if (!packet)
        {
            OLO_CORE_ERROR("Renderer3D::DrawMesh: Failed to allocate command packet!");
            return nullptr;
        }
        auto* cmd = packet->GetCommandData<DrawMeshCommand>();
        cmd->header.type = CommandType::DrawMesh;

        // Store asset handles and renderer IDs (POD).
        cmd->meshHandle = meshToUse->GetHandle();
        cmd->vertexArrayID = vertexArrayID;
        cmd->indexCount = meshToUse->GetIndexCount();
        cmd->baseIndex = meshToUse->GetBaseIndex();
        // An unresolved draw stays visible and starts stationary. Only a
        // committed record can identify this particular submesh last frame.
        cmd->SetStaticTransform(modelMatrix);
        cmd->gpuSceneDrawLink = gpuSceneDrawLink;
        cmd->entityID = entityID;
        cmd->shaderHandle = material.ShaderHandle;
        cmd->materialDataIndex = material.MaterialDataIndex;
        cmd->renderStateIndex = MirrorsWinding(modelMatrix) ? material.MirroredRenderStateIndex : material.RenderStateIndex;

        // No bone matrices for non-animated mesh.
        cmd->isAnimatedMesh = false;
        cmd->boneBufferOffset = 0;
        cmd->boneCount = 0;

        // The occlusion query the dispatcher gates this draw on, if any.
        cmd->occlusionQueryIndex = selection.OcclusionQueryIndex;

        packet->SetCommandType(cmd->header.type);
        packet->SetDispatchFunction(CommandDispatch::GetDispatchFunction(cmd->header.type));

        // Set sort key for optimal command sorting. The view's own matrix, not
        // CommandDispatch's: a worker has no dispatch view.
        PacketMetadata metadata = packet->GetMetadata();
        const u32 shaderID = material.ShaderID.Index & 0xFFFF; // 16-bit shader ID.
        const u32 depth = ComputeDepthForSortKeyWithView(modelMatrix, s_Data.View.ViewMatrix);
        if (material.Blended)
            metadata.m_SortKey = DrawKey::CreateTransparent(0, ViewLayerType::ThreeD, shaderID, material.MaterialID, depth);
        else
            metadata.m_SortKey = DrawKey::CreateOpaque(0, ViewLayerType::ThreeD, shaderID, material.MaterialID, depth);
        if (material.DebugDraw)
            metadata.m_SortKey.SetViewLayer(ViewLayerType::UI);
        metadata.m_IsStatic = isStatic;
        metadata.m_DebugName = GetMeshDebugName(meshToUse);
        packet->SetMetadata(metadata);
        return packet;
    }

    void Renderer3D::StageFarFieldCandidate(CommandPacket* packet, const MeshDrawSelection& selection,
                                            const MeshDrawMaterial& material, const glm::mat4& modelMatrix, bool isStatic,
                                            const LODGroup* lodGroup)
    {
        // Keep the nominal, independently culled packet. Only the main
        // bucket may replace it, after checking the entire instance group.
        if (!material.FarFieldEligible || !isStatic || !lodGroup || selection.LOD.SelectedLODIndex < 0 ||
            !lodGroup->HasErrorData() || s_Data.OcclusionCullingEnabled)
        {
            return;
        }
        packet->GetCommandData<DrawMeshCommand>()->farFieldCandidate =
            s_Data.Pipeline->FrameCorePasses.Scene->GetFarFieldHLOD().Stage(selection.Drawn->GetMeshSource(), modelMatrix,
                                                                            s_Data.View.LODView);
    }

    CommandPacket* Renderer3D::DrawMesh(const Ref<Mesh>& mesh, const glm::mat4& modelMatrix, const Material& material, bool isStatic, i32 entityID, const LODGroup* lodGroup, u32 gpuSceneDrawLink)
    {
        OLO_PROFILE_FUNCTION();
        if (!s_Data.Pipeline->FrameCorePasses.Scene)
        {
            OLO_CORE_ERROR("Renderer3D::DrawMesh: ScenePass is null!");
            return nullptr;
        }

        MeshDrawSelection selection = SelectMeshDraw(mesh, modelMatrix, isStatic, lodGroup);
        ResolveMeshOcclusion(selection, material, modelMatrix, entityID);
        CountMeshSelection(selection);
        if (selection.Result != MeshDrawSelection::Outcome::Draw)
            return nullptr;

        const MeshDrawMaterial draw = ResolveMeshDrawMaterial(material);
        CommandPacket* packet = BuildMeshPacket(selection, draw, modelMatrix, isStatic, entityID, gpuSceneDrawLink, nullptr);
        if (!packet)
            return nullptr;

        if (draw.Stream != RenderStreamType::Geometry)
        {
            // Submit to the overlay bucket directly; return nullptr so the
            // caller's follow-up SubmitPacket(packet) becomes a safe no-op
            // (same pattern DrawSkybox/DrawInfiniteGrid use).
            SubmitRenderStreamPacket(draw.Stream, packet);
            return nullptr;
        }

        StageFarFieldCandidate(packet, selection, draw, modelMatrix, isStatic, lodGroup);
        return packet;
    }

    Renderer3D::InstancedShaderRouting Renderer3D::SelectInstancedShaderRouting(const Material& material, bool skinned)
    {
        // Deferred G-Buffer routing — mirrors DrawMesh() exactly (see its
        // comment for the full rationale). Instanced draws share the same
        // InstanceBlock_Vertex.glsl / SSBO_INSTANCE_DATA mechanism as
        // non-instanced draws (gl_InstanceIndex resolves to 0 for a
        // single-instance draw), so PBRGBufferShader (PBR_GBuffer.glsl) is
        // already instancing-capable — no separate shader variant needed.
        // Shared by DrawMeshInstanced's CPU-cull path and
        // SubmitGPUCulledInstanced's GPU-cull path so the two can't drift
        // apart the way the pre-#515 routing bug did.
        InstancedShaderRouting routing;
        if (material.GetShader())
        {
            routing.ShaderToUse = material.GetShader();
            // Forward-only override on the Deferred path would alias its
            // output locations onto G-Buffer slots. Reroute to
            // ForwardOverlayPass so the override gets the forward FB layout
            // it was authored against.
            if (s_Data.Settings.Path == RenderingPath::Deferred && s_Data.Pipeline->RenderStreamPasses.ForwardOverlay &&
                !IsDeferredCapableShader(routing.ShaderToUse))
            {
                routing.OverlayRoute = true;
            }
        }
        else
        {
            // Transmission (issue #970) and alpha blending (issue #1404) have no
            // G-Buffer representation — see ShouldRerouteToForwardOverlay at the
            // top of this file.
            const auto& forward = skinned ? s_Data.PBRSkinnedShader : s_Data.PBRShader;
            const auto& gbuffer = skinned ? s_Data.PBRGBufferSkinnedShader : s_Data.PBRGBufferShader;
            const bool deferred = s_Data.Settings.Path == RenderingPath::Deferred;
            if (ShouldRerouteToForwardOverlay(
                    material, deferred, s_Data.Pipeline->RenderStreamPasses.ForwardOverlay != nullptr, forward))
            {
                routing.ShaderToUse = forward;
                routing.OverlayRoute = true;
            }
            else if (deferred && gbuffer)
                routing.ShaderToUse = gbuffer;
            else
                routing.ShaderToUse = forward;
        }
        return routing;
    }

    CommandPacket* Renderer3D::DrawMeshInstanced(const Ref<Mesh>& mesh, std::span<const glm::mat4> transforms, const Material& material, bool isStatic, u64 ownerKey)
    {
        OLO_PROFILE_FUNCTION();
        if (transforms.size() > static_cast<sizet>(std::numeric_limits<i32>::max()))
            return nullptr;
        TArray<InstanceData> members;
        members.Reserve(static_cast<i32>(transforms.size()));
        for (const auto& transform : transforms)
        {
            auto& member = members.AddDefaulted_GetRef();
            member.Transform = transform;
        }
        return DrawMeshInstanced(mesh, { members.GetData(), transforms.size() }, material, isStatic, ownerKey);
    }

    bool Renderer3D::UsesGPUInstanceCull(sizet instanceCount, bool isStatic)
    {
        const bool enabled = s_Data.FrustumCullingEnabled && (isStatic || s_Data.DynamicCullingEnabled);
        return GPUCullRouting::UseGPUCull(enabled, s_Data.GPUFrustumCuller && s_Data.GPUFrustumCuller->IsUsable(),
                                          instanceCount, s_Data.GPUCullThreshold);
    }

    CommandPacket* Renderer3D::BuildDrawMeshInstancedPacket(const Ref<Mesh>& mesh, std::span<const InstanceData> instances,
                                                            const Material& material, bool isStatic,
                                                            bool& outOverlayRoute, TArray64<u32>& visibleIndices,
                                                            std::span<const u32> drawLinks, bool frustumCull)
    {
        outOverlayRoute = false;
        if (!s_Data.Pipeline->FrameCorePasses.Scene)
        {
            OLO_CORE_ERROR("Renderer3D::DrawMeshInstanced: ScenePass is null!");
            return nullptr;
        }
        const auto count = static_cast<i32>(instances.size());
        s_Data.Frame.Stats.TotalMeshes += static_cast<u32>(count);
        if (frustumCull && UsesGPUInstanceCull(instances.size(), isStatic))
        {
            auto pending = Ref<PendingInstanceCull>::Create();
            pending->Source = mesh;
            pending->Surface = material;
            pending->IsStatic = isStatic;
            pending->Instances.Append(instances.data(), count);
            pending->Links.Append(drawLinks.data(), count);
            s_Data.Frame.PendingInstanceCulls.Add(std::move(pending));
            return nullptr;
        }

        // Project all lanes with the same survivor indices. The non-culling
        // route keeps the original order and needs no index array.
        const bool cullEnabled = frustumCull && s_Data.FrustumCullingEnabled && (isStatic || s_Data.DynamicCullingEnabled);
        TArray<glm::mat4> activeTransforms;
        activeTransforms.Reserve(count);
        visibleIndices.Reset();
        if (cullEnabled)
        {
            BoundingSphere localSphere = mesh->GetBoundingSphere();
            localSphere.Radius *= 1.3f;
            visibleIndices.Reserve(count);
            for (sizet i = 0; i < instances.size(); ++i)
            {
                const auto& t = instances[i].Transform;
                if (s_Data.View.ViewFrustum.IsBoundingSphereVisible(localSphere.Transform(t)))
                {
                    activeTransforms.Add(t);
                    visibleIndices.Add(static_cast<u32>(i));
                }
            }
            s_Data.Frame.Stats.CulledMeshes += static_cast<u32>(count - activeTransforms.Num());
            if (activeTransforms.IsEmpty())
                return nullptr;
        }
        else
        {
            for (const auto& member : instances)
                activeTransforms.Add(member.Transform);
        }

        // Allocate space in FrameDataBuffer for instance transforms.
        FrameDataBuffer& frameBuffer = FrameDataBufferManager::Get();
        u32 transformCount = static_cast<u32>(activeTransforms.Num());
        u32 transformOffset = frameBuffer.AllocateTransforms(transformCount);
        if (transformOffset == UINT32_MAX)
        {
            OLO_CORE_ERROR("Renderer3D::DrawMeshInstanced: Failed to allocate transform buffer space");
            return nullptr;
        }
        frameBuffer.WriteTransforms(transformOffset, activeTransforms.GetData(), transformCount);

        // Replay resolves each surviving member, independent of source order.
        u32 linkOffset = UINT32_MAX;
        if (!drawLinks.empty())
        {
            linkOffset = frameBuffer.AllocateGPUSceneLinks(transformCount);
            if (linkOffset != UINT32_MAX)
            {
                if (transformCount == drawLinks.size())
                    frameBuffer.WriteGPUSceneLinks(linkOffset, drawLinks.data(), transformCount);
                else
                {
                    // Compact in the same order as the transform stream.
                    TArray<u32> visibleLinks;
                    visibleLinks.Reserve(static_cast<i32>(transformCount));
                    for (const u32 index : visibleIndices)
                        visibleLinks.Add(drawLinks[index]);
                    frameBuffer.WriteGPUSceneLinks(linkOffset, visibleLinks.GetData(), transformCount);
                }
            }
        }
        const InstancedShaderRouting routing = SelectInstancedShaderRouting(material);
        const Ref<Shader>& shaderToUse = routing.ShaderToUse;
        if (!shaderToUse)
        {
            OLO_CORE_ERROR("Renderer3D::DrawMeshInstanced: No shader available!");
            return nullptr;
        }

        // Validate before allocating a packet so an invalid draw doesn't
        // consume packet-arena storage it will never submit (matches
        // DrawMesh's ordering).
        const RHI::ResourceHandle vertexArrayID = mesh->GetVertexArray()->GetRHIHandle();
        const RHI::ResourceHandle shaderRendererID = shaderToUse->GetRHIHandle();
        if (!ValidateDrawMeshResources("Renderer3D::DrawMeshInstanced", vertexArrayID, shaderRendererID))
            return nullptr;

        // Create POD command.
        CommandPacket* packet = routing.OverlayRoute
                                    ? CreateForwardOverlayDrawCall<DrawMeshInstancedCommand>()
                                    : CreateDrawCall<DrawMeshInstancedCommand>();
        if (!packet)
            return nullptr;
        auto* cmd = packet->GetCommandData<DrawMeshInstancedCommand>();
        cmd->header.type = CommandType::DrawMeshInstanced;

        // Store asset handles and renderer IDs (POD).
        cmd->meshHandle = mesh->GetHandle();
        cmd->vertexArrayID = vertexArrayID;
        cmd->indexCount = mesh->GetIndexCount();
        cmd->baseIndex = mesh->GetBaseIndex();
        cmd->instanceCount = transformCount;
        cmd->transformBufferOffset = transformOffset;
        cmd->prevTransformBufferOffset = UINT32_MAX;
        cmd->gpuSceneLinkBufferOffset = linkOffset;
        cmd->requiresGPUSceneLinks = !drawLinks.empty();
        cmd->transformCount = transformCount;
        cmd->shaderHandle = shaderToUse->GetHandle();

        // Material data via table.
        cmd->materialDataIndex = FrameDataBufferManager::Get().AllocateMaterialData(
            CreatePODMaterialDataForMaterial(material, shaderRendererID));

        // Render state via table. DrawMeshInstanced split the batch, so its first
        // member speaks for all of them.
        cmd->renderStateIndex = FrameDataBufferManager::Get().AllocateRenderState(
            CreatePODRenderStateForMaterial(material, MirrorsWinding(activeTransforms[0])));

        cmd->isAnimatedMesh = false;
        cmd->boneBufferOffset = 0;
        cmd->boneCountPerInstance = 0;

        packet->SetCommandType(cmd->header.type);
        packet->SetDispatchFunction(CommandDispatch::GetDispatchFunction(cmd->header.type));

        // Set sort key for instanced mesh commands (use first transform for depth).
        PacketMetadata metadata = packet->GetMetadata();
        u32 shaderID = shaderRendererID.Index & 0xFFFF;
        u32 materialID = ComputeMaterialID(material);
        u32 depth = ComputeDepthForSortKey(activeTransforms[0]);
        if (material.GetFlag(MaterialFlag::Blend))
            metadata.m_SortKey = DrawKey::CreateTransparent(0, ViewLayerType::ThreeD, shaderID, materialID, depth);
        else
            metadata.m_SortKey = DrawKey::CreateOpaque(0, ViewLayerType::ThreeD, shaderID, materialID, depth);
        metadata.m_IsStatic = isStatic;
        metadata.m_DebugName = GetMeshDebugName(mesh);
        packet->SetMetadata(metadata);

        // Finish the authored lanes before submitting to the overlay.
        outOverlayRoute = routing.OverlayRoute;
        return packet;
    }

    CommandPacket* Renderer3D::DrawMeshInstanced(const Ref<Mesh>& mesh, std::span<const InstanceData> instances, const Material& material, bool isStatic, u64 ownerKey,
                                                 std::span<const u32> drawLinks, bool frustumCull, const LODGroup* lodGroup)
    {
        OLO_PROFILE_FUNCTION();
        if (!mesh || instances.empty() || instances.size() > static_cast<sizet>(std::numeric_limits<i32>::max()))
            return nullptr;
        TArray<u32> stagedLinks;
        if (drawLinks.empty())
        {
            // Callers without pre-staged records supply a stable owner or
            // share the mesh's identity. Assign IDs before packet splitting.
            const u64 owner = ownerKey ? ownerKey : static_cast<u64>(mesh->GetHandle());
            const auto key = ResolveGPUSceneMaterialKey(&material, owner, nullptr, mesh->GetSubmeshIndex());
            ExtractGPUSceneMaterial(key, material);
            stagedLinks.Reserve(static_cast<i32>(instances.size()));
            for (const auto& member : instances)
            {
                // The high half is disjoint from authored inline IDs.
                const u64 id = member.StableID ? member.StableID : InstancedMeshComponent::AssetStableIDNamespace | static_cast<u64>(stagedLinks.Num());
                stagedLinks.Add(ExtractGPUSceneMesh(owner, id, mesh->GetMeshSource(), mesh->GetSubmeshIndex(),
                                                    member.Transform, key, GPUSceneDrawLinkRequest::Link,
                                                    {}, InstanceTint(member.Color)));
            }
            drawLinks = { stagedLinks.GetData(), instances.size() };
        }
        // One draw per level of detail in use (#2354). Each record above is of the batch's own mesh,
        // so an instance keeps its ID, its history and its colour when it takes another level.
        if (lodGroup && !lodGroup->Levels.IsEmpty() && drawLinks.size() == instances.size() && !Levers::InstancedFullDetail())
        {
            const auto levelOf = [&](const InstanceData& member)
            { return SelectLODIndex(mesh, member.Transform, s_Data.View.LODView, lodGroup); };
            const auto submit = [&](i32 level, auto members, auto links)
            {
                Ref<Mesh> drawn;
                const LODSelectionResult selected = ResolveLODMesh(mesh, lodGroup, level, drawn);
                if (!drawn)
                    return; // submesh 0 draws an authored proxy for the whole mesh (#1933)
                auto* packet = DrawMeshInstanced(drawn, members, material, isStatic, ownerKey, links, frustumCull);
                if (!packet)
                    return;
                if (selected.SelectedLODIndex >= 0)
                {
                    const u32 count = packet->GetCommandData<DrawMeshInstancedCommand>()->instanceCount;
                    auto& stats = s_Data.Frame.Stats;
                    if (selected.SelectedLODIndex >= stats.ObjectsPerLODLevel.Num())
                        stats.ObjectsPerLODLevel.SetNumZeroed(static_cast<i64>(selected.SelectedLODIndex + 1));
                    stats.ObjectsPerLODLevel[selected.SelectedLODIndex] += count;
                    if (selected.Switched)
                        stats.LODSwitches += count;
                }
                SubmitPacket(packet);
            };
            ForEachInstanceLevel(instances, drawLinks, levelOf, submit);
            return nullptr;
        }
        if (drawLinks.size() != instances.size() || instances.size() > CommandBucketConfig::kMaxDispatchableMeshInstances)
        {
            // Each slice fits a single draw. As with the overlay route, own
            // submission here and leave no packet for the caller to resubmit.
            const auto submit = [&](auto members, auto links)
            {
                if (auto* packet = DrawMeshInstanced(mesh, members, material, isStatic, ownerKey, links, frustumCull))
                    SubmitPacket(packet);
            };
            if (!ForEachLinkedInstancePacket(instances, drawLinks, submit))
                OLO_CORE_ERROR("DrawMeshInstanced: expected one draw link per instance");
            return nullptr;
        }

        // One draw culls one side, so a batch that holds mirrored and plain members
        // becomes one draw of each. A two-sided material culls neither.
        if (!material.GetFlag(MaterialFlag::TwoSided))
        {
            const auto submit = [&](auto members, auto links)
            {
                if (auto* packet = DrawMeshInstanced(mesh, members, material, isStatic, ownerKey, links, frustumCull))
                    SubmitPacket(packet);
            };
            if (SplitMixedHandedness(instances, drawLinks, submit))
                return nullptr;
        }

        // The instance colour is applied by the four PBR programs (issue
        // #1691). A material that brings its own shader is drawn with that
        // shader, and nothing here can know whether it reads the lane, so a
        // tinted batch on one says so instead of leaving the author to find the
        // colour missing. Once per shader, and a white batch scans to its end
        // only while the material keeps a shader of its own. A shader is
        // remembered by its name, not its address: a reload or a scene change
        // frees the object, and the next shader can be handed the same address.
        const Ref<Shader>& ownShader = material.GetShader();
        const Shader* const ownShaderPtr = ownShader.Raw();
        const bool isEnginePbrProgram = ownShaderPtr == s_Data.PBRShader.Raw() || ownShaderPtr == s_Data.PBRSkinnedShader.Raw() ||
                                        ownShaderPtr == s_Data.PBRGBufferShader.Raw() ||
                                        ownShaderPtr == s_Data.PBRGBufferSkinnedShader.Raw();
        if (ownShaderPtr != nullptr && !isEnginePbrProgram && AnyInstanceIsTinted(instances))
        {
            constexpr sizet kMaxReportedShaders = 8;
            static std::mutex s_ReportedMutex;
            static std::array<sizet, kMaxReportedShaders> s_Reported{};
            static sizet s_ReportedCount = 0;
            const sizet nameHash = std::hash<std::string_view>{}(ownShader->GetName());
            const std::scoped_lock lock(s_ReportedMutex);
            const auto reportedEnd = s_Reported.begin() + static_cast<std::ptrdiff_t>(s_ReportedCount);
            if (s_ReportedCount < kMaxReportedShaders && std::find(s_Reported.begin(), reportedEnd, nameHash) == reportedEnd)
            {
                s_Reported[s_ReportedCount++] = nameHash;
                OLO_CORE_WARN("Renderer3D::DrawMeshInstanced: instances with a colour other than white are drawn with the "
                              "material's own shader '{}'. Only the engine's PBR programs are known to apply an instance "
                              "colour (albedo *= instances[v_InstanceIndex].Color.rgb); if this shader does not, the "
                              "colour is not shown (issue #1691). Reported once per shader{}.",
                              ownShader->GetName(),
                              s_ReportedCount == kMaxReportedShaders ? "; further shaders are not reported" : "");
            }
        }

        bool overlayRoute = false;
        TArray64<u32> visibleIndices;
        CommandPacket* packet = BuildDrawMeshInstancedPacket(mesh, instances, material, isStatic, overlayRoute, visibleIndices, drawLinks, frustumCull);
        if (!packet)
            return nullptr; // entirely culled, alloc failure, or the GPU-cull path already fully handled submission

        // Post-cull instance count from the produced packet — the transform-only
        // overload may have filtered out frustum-culled instances. We only
        // populate the auxiliary streams for the surviving subset to keep the
        // i-th color/custom/entityID aligned with the i-th transform.
        auto* cmd = packet->GetCommandData<DrawMeshInstancedCommand>();
        const u32 visibleCount = cmd->instanceCount;
        if (instances.size() == 1 && !drawLinks.empty() && instances.front().CrowdPose.z == BakedStrandTag)
        {
            // The scene band already includes the upscale preset. Dynamic
            // resolution can further restrict its active viewport.
            const auto height = s_Data.Pipeline->FrameCorePasses.Scene->GetFramebufferSpecification().Height;
            cmd->strandSceneHeight = s_Data.RGraph ? std::min(height, s_Data.RGraph->GetRenderHeight()) : height;
        }
        if (visibleCount == 0)
        {
            if (overlayRoute)
            {
                SubmitForwardOverlayPacket(packet);
                return nullptr;
            }
            return packet;
        }

        // Without culling the source stream is already contiguous.
        if (visibleIndices.IsEmpty())
        {
            visibleIndices.SetNumUninitialized(visibleCount);
            std::iota(visibleIndices.GetData(), visibleIndices.GetData() + visibleCount, 0u);
        }

        FrameDataBuffer& frameBuffer = FrameDataBufferManager::Get();
        u32 colorOffset = frameBuffer.AllocateColors(visibleCount);
        u32 customOffset = frameBuffer.AllocateCustoms(visibleCount);
        u32 entityIDOffset = frameBuffer.AllocateEntityIDs(visibleCount);

        if (colorOffset != UINT32_MAX)
        {
            std::vector<glm::vec4> colors;
            colors.reserve(visibleCount);
            for (u32 idx : visibleIndices)
                colors.push_back(instances[idx].Color);
            frameBuffer.WriteColors(colorOffset, colors.data(), visibleCount);
            cmd->colorBufferOffset = colorOffset;
        }
        if (customOffset != UINT32_MAX)
        {
            std::vector<f32> customs;
            customs.reserve(visibleCount);
            for (u32 idx : visibleIndices)
                customs.push_back(instances[idx].Custom);
            frameBuffer.WriteCustoms(customOffset, customs.data(), visibleCount);
            cmd->customBufferOffset = customOffset;
        }
        if (entityIDOffset != UINT32_MAX)
        {
            std::vector<i32> ids;
            ids.reserve(visibleCount);
            for (u32 idx : visibleIndices)
                ids.push_back(instances[idx].EntityID);
            frameBuffer.WriteEntityIDs(entityIDOffset, ids.data(), visibleCount);
            cmd->entityIDBufferOffset = entityIDOffset;
        }

        // Per-instance baked lightmap regions (issue #867). The authored
        // InstanceData already carried a LightmapScaleOffset lane and the
        // dispatcher already reads one per instance
        // (CommandDispatch::DrawMeshInstancedCommand), but nothing ever
        // allocated the stream in between — so every instanced draw resolved to
        // the all-zero "no lightmap" sentinel however carefully the region was
        // authored. This is that missing hop.
        //
        // Allocated only when some surviving instance actually has a region:
        // the sentinel costs nothing downstream, and a foliage batch of 10k
        // unbaked instances should not pay a 160 KB frame allocation to say so.
        // Rides the generic vec4 (Colors) stream under its own offset, exactly
        // as CommandBucket::BatchCommands does for the batched single-draw case.
        const bool anyLightmapRegion =
            std::any_of(visibleIndices.GetData(), visibleIndices.GetData() + visibleCount,
                        [&instances](u32 idx)
                        { return instances[idx].LightmapScaleOffset.x > 0.0f; });
        if (anyLightmapRegion)
        {
            if (u32 lightmapOffset = frameBuffer.AllocateColors(visibleCount); lightmapOffset != UINT32_MAX)
            {
                std::vector<glm::vec4> regions;
                regions.reserve(visibleCount);
                for (u32 idx : visibleIndices)
                    regions.push_back(instances[idx].LightmapScaleOffset);
                frameBuffer.WriteColors(lightmapOffset, regions.data(), visibleCount);
                cmd->lightmapRegionBufferOffset = lightmapOffset;
            }
            else
            {
                // Its own warning rather than sharing the tint stream's: a
                // dropped tint is a cosmetic regression, a dropped region is
                // "this batch silently lost its baked GI".
                OLO_CORE_WARN_TAG("Renderer3D",
                                  "instance vec4 stream exhausted — {} instances lose their baked lightmap "
                                  "regions this frame and fall back to probes/IBL",
                                  visibleCount);
            }
        }

        if (overlayRoute)
        {
            // Submit to the overlay bucket now that Color/Custom/EntityID
            // are patched onto the packet; return nullptr so the caller's
            // follow-up SubmitPacket(packet) becomes a safe no-op (same
            // pattern DrawMesh/DrawMeshInstanced(transforms) use).
            SubmitForwardOverlayPacket(packet);
            return nullptr;
        }

        return packet;
    }

    static void FillIndirectMeshPacket(CommandPacket* packet, const Ref<Mesh>& mesh, const Ref<Shader>& shader,
                                       u32 materialDataIndex, u32 renderStateIndex, u32 memberCount,
                                       RHI::ResourceHandle outputInstanceBuffer, RHI::ResourceHandle indirectBuffer,
                                       RHI::ResourceHandle rootDataBuffer, u32 rootDataAddressOffsetBytes, bool atlasSkinning)
    {
        auto* cmd = packet->GetCommandData<DrawMeshInstancedCommand>();
        const auto vertexArrayID = mesh->GetVertexArray()->GetRHIHandle();
        cmd->header.type = CommandType::DrawMeshInstanced;
        cmd->meshHandle = mesh->GetHandle();
        cmd->vertexArrayID = vertexArrayID;
        cmd->indexCount = mesh->GetIndexCount();
        cmd->baseIndex = mesh->GetBaseIndex();
        // Pre-cull count for the profiler; the GPU determines the real
        // survivor count at draw time via the indirect command.
        cmd->transformCount = memberCount;
        cmd->instanceCount = memberCount;
        cmd->shaderHandle = shader->GetHandle();
        cmd->materialDataIndex = materialDataIndex;
        cmd->renderStateIndex = renderStateIndex;
        cmd->isAnimatedMesh = atlasSkinning;
        cmd->boneCountPerInstance = 0;
        cmd->cullOutputInstanceBufferID = outputInstanceBuffer;
        cmd->cullIndirectBufferID = indirectBuffer;
        cmd->cullRootDataBufferID = rootDataBuffer;
        cmd->cullRootDataAddressOffsetBytes = rootDataAddressOffsetBytes;

        packet->SetCommandType(cmd->header.type);
        packet->SetDispatchFunction(CommandDispatch::GetDispatchFunction(cmd->header.type));
    }

    bool Renderer3D::SubmitCrowdTiers(const std::array<Ref<Mesh>, 3>& meshes, const Material& material,
                                      u32 memberCount, const CrowdCull& cull)
    {
        const auto routing = SelectInstancedShaderRouting(material, true);
        if (!routing.ShaderToUse)
            return false;
        const auto program = routing.ShaderToUse->GetRHIHandle();
        auto& frame = FrameDataBufferManager::Get();
        const auto materialIndex = frame.AllocateMaterialData(CreatePODMaterialDataForMaterial(material, program));
        // The GPU sorts the members into these draws, so one state serves them all: a
        // member with a mirroring transform would show its inside (#2234).
        const auto stateIndex = frame.AllocateRenderState(CreatePODRenderStateForMaterial(material, false));
        if (materialIndex == INVALID_MATERIAL_DATA_INDEX || stateIndex == INVALID_RENDER_STATE_INDEX)
            return false;
        std::array<CommandPacket*, 3> packets{};
        for (u32 tier = 0; tier < packets.size(); ++tier)
        {
            const auto& mesh = meshes[tier];
            if (!mesh || !mesh->GetVertexArray() || !cull.Instances(tier).IsValid() || !cull.Indirect(tier).IsValid() ||
                !ValidateDrawMeshResources("Renderer3D::SubmitCrowdTiers", mesh->GetVertexArray()->GetRHIHandle(), program))
                return false;
            auto* packet = routing.OverlayRoute ? CreateForwardOverlayDrawCall<DrawMeshInstancedCommand>()
                                                : CreateDrawCall<DrawMeshInstancedCommand>();
            if (!packet)
                return false;
            FillIndirectMeshPacket(packet, mesh, routing.ShaderToUse, materialIndex, stateIndex, memberCount,
                                   cull.Instances(tier), cull.Indirect(tier), {}, 0, true);
            auto metadata = packet->GetMetadata();
            metadata.m_SortKey = DrawKey::CreateOpaque(0, ViewLayerType::ThreeD, program.Index & 0xffff, ComputeMaterialID(material), 0);
            metadata.m_DebugName = GetMeshDebugName(mesh);
            packet->SetMetadata(metadata);
            packets[tier] = packet;
        }
        // Publish only the complete set. A failed allocation can then take
        // the independent draw path without drawing any member twice.
        for (auto* packet : packets)
            if (routing.OverlayRoute)
                SubmitForwardOverlayPacket(packet);
            else
                SubmitPacket(packet);
        return true;
    }

    void Renderer3D::FlushInstanceCulls()
    {
        for (auto& pending : s_Data.Frame.PendingInstanceCulls)
        {
            auto& members = pending->Instances;
            const glm::mat4 firstWorld = members[0].Transform;
            CullLinkUse linkUse;
            for (i32 i = 0; i < members.Num(); ++i)
            {
                const auto* link = GetGPUSceneDrawLink(pending->Links[i]);
                ResolveCullMember<OloEngine::GPUFrustumCuller>(members[i], link, GetRenderOrigin());
                const bool resolved = link && link->m_Resolved;
                linkUse.Records |= resolved;
                linkUse.Fallback |= !resolved;
            }
            // As on CPU replay, a mixed batch contributes to both counts.
            s_Data.Frame.Stats.LinkedCullBatches += linkUse.Records ? 1u : 0u;
            s_Data.Frame.Stats.FallbackCullBatches += linkUse.Fallback ? 1u : 0u;
            if (auto* packet = SubmitGPUCulledInstanced(pending->Source,
                                                        { members.GetData(), static_cast<sizet>(members.Num()) },
                                                        pending->Surface, pending->IsStatic, firstWorld, linkUse))
                SubmitPacket(packet);
        }
        s_Data.Frame.PendingInstanceCulls.Reset();
    }

    CommandPacket* Renderer3D::SubmitGPUCulledInstanced(const Ref<Mesh>& mesh, std::span<const InstanceData> packed,
                                                        const Material& material, bool isStatic, const glm::mat4& firstWorld,
                                                        CullLinkUse linkUse)
    {
        OLO_PROFILE_FUNCTION();
        ++s_Data.Frame.Stats.GPUCulledInstanceBatches;

        // Run the GPU cull. RadiusExpansion folds the CPU path's two safety
        // multipliers (1.3 × 1.05 = 1.365) into a single uniform so the two
        // paths produce identical visibility decisions (verified by
        // GPUFrustumCullParityTest in tests/Rendering/).
        BoundingSphere localSphere = mesh->GetBoundingSphere();
        constexpr f32 kRadiusExpansion = 1.3f * 1.05f;
        const glm::vec4 sphereUniform{ localSphere.Center, localSphere.Radius };

        // Deferred G-Buffer routing — mirrors DrawMeshInstanced()/DrawMesh().
        // See SelectInstancedShaderRouting for why PBRGBufferShader needs no
        // separate instanced shader variant.
        const InstancedShaderRouting routing = SelectInstancedShaderRouting(material);
        const Ref<Shader>& shaderToUse = routing.ShaderToUse;
        const bool overlayRoute = routing.OverlayRoute;
        if (!shaderToUse)
        {
            OLO_CORE_ERROR("Renderer3D::SubmitGPUCulledInstanced: No shader available!");
            return nullptr;
        }
        const RHI::ResourceHandle vertexArrayID = mesh->GetVertexArray()->GetRHIHandle();
        const RHI::ResourceHandle shaderRendererID = shaderToUse->GetRHIHandle();
        if (!ValidateDrawMeshResources("Renderer3D::SubmitGPUCulledInstanced", vertexArrayID, shaderRendererID))
            return nullptr;

        // Material / render state allocated once; both phase-1 and phase-2
        // packets reference the same indices.
        const u32 materialDataIndex = FrameDataBufferManager::Get().AllocateMaterialData(
            CreatePODMaterialDataForMaterial(material, shaderRendererID));
        const u32 renderStateIndex = FrameDataBufferManager::Get().AllocateRenderState(
            CreatePODRenderStateForMaterial(material, MirrorsWinding(firstWorld)));

        const u32 shaderID = shaderRendererID.Index & 0xFFFF;
        const u32 materialID = ComputeMaterialID(material);
        const u32 sortDepth = ComputeDepthForSortKey(firstWorld);

        // Build one DrawMeshInstancedCommand packet over a (survivors, indirect)
        // buffer pair. The dispatcher takes the indirect-draw branch because
        // `cullIndirectBufferID` is non-zero — skipping the FrameDataBuffer
        // scratch loop and binding the pre-culled survivors at SSBO_INSTANCE_DATA.
        const auto buildPacket = [&](RHI::ResourceHandle outputInstanceBuffer,
                                     RHI::ResourceHandle indirectBuffer,
                                     RHI::ResourceHandle rootDataBuffer = {},
                                     const u32 rootDataAddressOffsetBytes = 0u) -> CommandPacket*
        {
            CommandPacket* packet = overlayRoute
                                        ? CreateForwardOverlayDrawCall<DrawMeshInstancedCommand>()
                                        : CreateDrawCall<DrawMeshInstancedCommand>();
            if (!packet)
                return nullptr;
            FillIndirectMeshPacket(packet, mesh, shaderToUse, materialDataIndex, renderStateIndex, static_cast<u32>(packed.size()),
                                   outputInstanceBuffer, indirectBuffer, rootDataBuffer, rootDataAddressOffsetBytes, false);
            auto* cmd = packet->GetCommandData<DrawMeshInstancedCommand>();
            cmd->cullUsesGPUSceneRecords = linkUse.Records;
            cmd->cullUsesGPUSceneFallback = linkUse.Fallback;
            // The indirect dispatcher bypasses the CPU instance upload and
            // its material bind. Reclaim slot 17 after either cull phase.
            packet->SetDispatchFunction([](const void* data, RendererAPI& api)
                                        {
                                            (void)Renderer3D::BindGPUSceneMaterials();
                                            CommandDispatch::DrawMeshInstanced(data, api); });

            PacketMetadata metadata = packet->GetMetadata();
            if (material.GetFlag(MaterialFlag::Blend))
                metadata.m_SortKey = DrawKey::CreateTransparent(0, ViewLayerType::ThreeD, shaderID, materialID, sortDepth);
            else
                metadata.m_SortKey = DrawKey::CreateOpaque(0, ViewLayerType::ThreeD, shaderID, materialID, sortDepth);
            metadata.m_IsStatic = isStatic;
            metadata.m_DebugName = GetMeshDebugName(mesh);
            packet->SetMetadata(metadata);
            return packet;
        };

        // Two-phase occlusion is switched OFF while the culling camera is frozen
        // (issue #726). Phase 2 rebuilds the pyramid from THIS frame's depth --
        // which is the observer's depth once frozen -- and that rebuild
        // overwrites the retained pyramid in place, destroying the frozen one
        // phase 1 tested against. The single-phase path below keeps culling
        // against the retained frozen pyramid, which is the honest answer: an
        // instance the frozen camera occluded stays occluded, which is the
        // property the whole feature rests on. See
        // docs/agent-rules/two-phase-occlusion-culling.md.
        // ...and never without the occlusion kernel: two-phase routes a phase-2
        // draw whose indirect command only that kernel writes.
        const bool depthTested = IsDepthTested(material);
        const bool hzbOcclusion = GPUCullRouting::UseTwoPhaseOcclusion(
            IsHZBOcclusionCullingEnabled(), IsCullingCameraFrozen(), s_Data.GPUFrustumCuller->HasOcclusionKernel(), depthTested);
        const bool deferred = (GetRendererSettings().Path == RenderingPath::Deferred);

        // Two-phase GPU-driven occlusion (#431): Forward / Forward+ with
        // HZB occlusion on. Phase 1 culls against the previous frame's HZB and
        // appends occluded survivors to a reject list; both the phase-1 draw and
        // a phase-2 draw are routed to GPUDrivenOcclusionPass, which re-tests the
        // reject list against this frame's depth after the phase-1 draws.
        if (GPUDrivenOcclusionPass* occlusionPass = (hzbOcclusion && !deferred) ? GetGPUOcclusionPass() : nullptr)
        {
            auto twoPhase = s_Data.GPUFrustumCuller->CullTwoPhasePhase1(
                packed, mesh->GetIndexCount(), mesh->GetBaseIndex(), sphereUniform, kRadiusExpansion);

            CommandPacket* phase1Packet = buildPacket(twoPhase.Phase1Output->GetStorage()->GetRHIHandle(),
                                                      twoPhase.Phase1Indirect->GetRHIHandle());
            CommandPacket* phase2Packet = buildPacket(twoPhase.Phase2Output->GetStorage()->GetRHIHandle(),
                                                      twoPhase.Phase2Indirect->GetRHIHandle());
            if (phase1Packet)
                SubmitRenderStreamPacket(RenderStreamType::GPUOcclusion, phase1Packet);
            if (phase2Packet)
                occlusionPass->SubmitPhase2(phase2Packet, twoPhase);
            return nullptr; // both phases handled by the pass; caller's SubmitPacket is a no-op
        }

        // Two-phase GPU-driven occlusion on the Deferred path (#486). Phase 1
        // draws through the normal ScenePass G-Buffer bucket — the phase-1 packet
        // is returned to the caller exactly like the single-phase deferred packet,
        // so the disocclusion-corrected path preserves the current G-Buffer fill.
        // The phase-1 cull already ran (against the previous frame's HZB) and
        // appended occluded survivors to a reject list; the phase-2 packet is
        // registered with DeferredGPUOcclusionPass, which rebuilds the HZB from
        // this frame's G-Buffer depth (occluders + phase-1 survivors) and draws
        // the disoccluded instances before AO / lighting.
        //
        // Excluded when overlayRoute: a forward-only material override has no
        // G-Buffer depth to reconstruct an HZB from, so it skips deferred
        // occlusion entirely and falls through to the frustum-only path below.
        if (DeferredGPUOcclusionPass* deferredOcclusionPass = (hzbOcclusion && deferred && !overlayRoute) ? GetDeferredGPUOcclusionPass() : nullptr)
        {
            auto twoPhase = s_Data.GPUFrustumCuller->CullTwoPhasePhase1(
                packed, mesh->GetIndexCount(), mesh->GetBaseIndex(), sphereUniform, kRadiusExpansion);

            if (CommandPacket* phase2Packet = buildPacket(twoPhase.Phase2Output->GetStorage()->GetRHIHandle(),
                                                          twoPhase.Phase2Indirect->GetRHIHandle()))
                deferredOcclusionPass->SubmitPhase2(phase2Packet, twoPhase);

            // Phase 1 → caller → ScenePass G-Buffer bucket.
            return buildPacket(twoPhase.Phase1Output->GetStorage()->GetRHIHandle(),
                               twoPhase.Phase1Indirect->GetRHIHandle());
        }

        // Single-phase path: frustum-only (occlusion off, or overlayRoute
        // bypassing deferred occlusion above) — drawn through the normal
        // ScenePass / G-Buffer bucket, or submitted directly to
        // ForwardOverlayPass when overlayRoute (mirrors DrawMeshInstanced()).
        GpuDrivenRootDataLayout reflectedRootLayout{};
        [[maybe_unused]] const bool hasGpuDrivenRootLayout = RenderCommand::QueryGpuDrivenRootDataLayout(
            shaderToUse->GetRHIHandle(), ShaderBindingLayout::SSBO_INSTANCE_DATA, reflectedRootLayout);
        // The neutral reflected layout is already exactly the culler's target
        // contract; a failed query leaves the value invalid and selects the
        // ordinary CPU-assembled root path.

        auto cullResult = s_Data.GPUFrustumCuller->Cull(
            packed, mesh->GetIndexCount(), mesh->GetBaseIndex(), sphereUniform, kRadiusExpansion, reflectedRootLayout,
            depthTested);
        CommandPacket* packet = buildPacket(cullResult.OutputBuffer->GetStorage()->GetRHIHandle(),
                                            cullResult.IndirectBuffer->GetRHIHandle(),
                                            cullResult.RootDataBuffer ? cullResult.RootDataBuffer->GetRHIHandle()
                                                                      : RHI::ResourceHandle{},
                                            cullResult.RootDataAddressOffsetBytes);
        if (overlayRoute)
        {
            if (packet)
                SubmitForwardOverlayPacket(packet);
            return nullptr; // caller's follow-up SubmitPacket(packet) becomes a safe no-op
        }
        return packet;
    }

    CommandPacket* Renderer3D::DrawAnimatedMesh(const Ref<Mesh>& mesh, const glm::mat4& modelMatrix, const Material& material, std::span<const glm::mat4> boneMatrices, bool isStatic, i32 entityID, u32 gpuSceneDrawLink)
    {
        // Delegate to the variant that accepts previous-frame bone matrices; pass an empty
        // vector so the callee treats prev as "same as current" (zero per-bone motion).
        constexpr std::span<const glm::mat4> s_EmptyPrev;
        return DrawAnimatedMesh(mesh, modelMatrix, material, boneMatrices, s_EmptyPrev, isStatic, entityID,
                                gpuSceneDrawLink);
    }

    CommandPacket* Renderer3D::DrawAnimatedMesh(const Ref<Mesh>& mesh, const glm::mat4& modelMatrix, const Material& material, std::span<const glm::mat4> boneMatrices, std::span<const glm::mat4> prevBoneMatrices, bool isStatic, i32 entityID, u32 gpuSceneDrawLink)
    {
        return DrawAnimatedMesh(mesh, modelMatrix, material, boneMatrices, prevBoneMatrices, isStatic, entityID, gpuSceneDrawLink, nullptr);
    }

    CommandPacket* Renderer3D::DrawAnimatedMesh(const Ref<Mesh>& mesh, const glm::mat4& modelMatrix, const Material& material, std::span<const glm::mat4> boneMatrices, std::span<const glm::mat4> prevBoneMatrices, bool isStatic, i32 entityID, u32 gpuSceneDrawLink, const InstanceData* member)
    {
        OLO_PROFILE_FUNCTION();

        if (!s_Data.Pipeline->FrameCorePasses.Scene)
        {
            OLO_CORE_ERROR("Renderer3D::DrawAnimatedMesh: ScenePass is null!");
            return nullptr;
        }

        ++s_Data.Frame.Stats.TotalMeshes;

        // For animated meshes, be more conservative with frustum culling
        // since bone transforms can move vertices significantly beyond rest pose bounds.
        if (s_Data.FrustumCullingEnabled && (isStatic || s_Data.DynamicCullingEnabled))
        {
            // For animated draws, expand the bounding sphere more aggressively to account for skinning deformation.
            if (!mesh || !mesh->GetMeshSource())
            {
                OLO_CORE_ERROR("Renderer3D::DrawAnimatedMesh: Invalid mesh or mesh source for frustum culling!");
                return nullptr;
            }

            BoundingSphere animatedSphere = mesh->GetTransformedBoundingSphere(modelMatrix);
            // Use a larger expansion factor for animated meshes to account for potential deformation.
            animatedSphere.Radius *= 2.0f; // More conservative than the standard 1.3f for static meshes.
            // ...plus the morph half of the same motion, which the 2x above does not
            // bound because it is a fudge for SKINNING (#1227).
            animatedSphere.Radius += MorphBoundsSlack(mesh, modelMatrix);

            if (!s_Data.View.ViewFrustum.IsBoundingSphereVisible(animatedSphere))
            {
                ++s_Data.Frame.Stats.CulledMeshes;
                return nullptr;
            }
        }

        if (!mesh || !mesh->GetMeshSource())
        {
            OLO_CORE_ERROR("Renderer3D::DrawAnimatedMesh: Invalid mesh or mesh source!");
            return nullptr;
        }

        auto meshSource = mesh->GetMeshSource();

        // Validate that the mesh supports skinning.
        OLO_CORE_ASSERT(meshSource->HasSkeleton(), "Animated mesh must have a skeleton!");
        OLO_CORE_ASSERT(!boneMatrices.empty(), "Bone matrices cannot be empty for animated mesh!");

        const auto* skeleton = meshSource->GetSkeleton();
        OLO_CORE_ASSERT(skeleton, "Mesh skeleton cannot be null!");

        // Validate bone matrix count matches skeleton bone count.
        if (boneMatrices.size() != skeleton->m_BoneNames.size())
        {
            OLO_CORE_ERROR("Bone matrices count ({}) must match skeleton bone count ({})",
                           boneMatrices.size(), skeleton->m_BoneNames.size());
            OLO_CORE_ASSERT(false, "Bone matrix count mismatch!");
        }

        static bool s_FirstRun = true;
        if (s_FirstRun)
        {
            OLO_CORE_INFO("Renderer3D::DrawAnimatedMesh: First animated mesh with {} bone influences", meshSource->GetBoneInfluences().Num());
            s_FirstRun = false;
        }

        if (!meshSource->HasBoneInfluences())
        {
            OLO_CORE_WARN("Renderer3D::DrawAnimatedMesh: Mesh has no bone influences (size: {}), falling back to regular mesh rendering",
                          meshSource->GetBoneInfluences().Num());
            return DrawMesh(mesh, modelMatrix, material, isStatic);
        }

        Ref<Shader> shaderToUse;
        // See DrawMesh() for the forward-only-shader → ForwardOverlayPass
        // rerouting rationale. The same reasoning applies here: forward-only
        // skinned draws would otherwise alias their MRT outputs onto the
        // G-Buffer slots and corrupt every subsequent pixel.
        bool overlayRoute = false;
        if (material.GetShader())
        {
            shaderToUse = material.GetShader();
            // Same deferred-capability guard as DrawMesh — a forward-only
            // override on the Deferred path must be rerouted to
            // ForwardOverlayPass so it doesn't alias forward outputs onto
            // G-Buffer slots.
            if (s_Data.Settings.Path == RenderingPath::Deferred && s_Data.Pipeline->RenderStreamPasses.ForwardOverlay &&
                !IsDeferredCapableShader(shaderToUse))
            {
                overlayRoute = true;
            }
        }
        else
        {
            // Transmission (issue #970) and alpha blending (issue #1404) have no
            // G-Buffer representation. The SKINNED forward shader has the same
            // closure and blend handling as the static one, so a rigged glass or
            // blended mesh reroutes exactly like a static one — this path was
            // missed on the first cut of #970 and rendered skinned glass opaque.
            const bool deferred = s_Data.Settings.Path == RenderingPath::Deferred;
            if (ShouldRerouteToForwardOverlay(material, deferred,
                                              s_Data.Pipeline->RenderStreamPasses.ForwardOverlay != nullptr,
                                              s_Data.PBRSkinnedShader))
            {
                shaderToUse = s_Data.PBRSkinnedShader;
                overlayRoute = true;
            }
            else if (deferred && s_Data.PBRGBufferSkinnedShader)
                shaderToUse = s_Data.PBRGBufferSkinnedShader;
            else
                shaderToUse = s_Data.PBRSkinnedShader;
        }

        if (!shaderToUse)
        {
            // No non-skinned substitute: a static shader would draw the mesh in
            // bind pose, which looks like an animation bug rather than a missing
            // shader. Refuse the draw and name the shader that is missing.
            static std::atomic<bool> s_LoggedMissingSkinnedShader{ false };
            if (!s_LoggedMissingSkinnedShader.exchange(true, std::memory_order_relaxed))
            {
                OLO_CORE_ERROR("Renderer3D::DrawAnimatedMesh: the skinned shader ({}) is not loaded, so skinned meshes are "
                               "not drawn. Check OloEngine.log for its compile errors.",
                               s_Data.Settings.Path == RenderingPath::Deferred ? "PBR_GBuffer_Skinned / PBR_MultiLight_Skinned"
                                                                               : "PBR_MultiLight_Skinned");
            }
            return nullptr;
        }

        if (boneMatrices.empty())
        {
            OLO_CORE_WARN("Renderer3D::DrawAnimatedMesh: No bone matrices provided, using identity matrices");
        }

        // Check if VAO is valid before proceeding.
        auto vertexArray = mesh->GetVertexArray();
        if (!vertexArray)
        {
            OLO_CORE_ERROR("Renderer3D::DrawAnimatedMesh: Mesh has null VAO (Vertex Array Object)!");
            return nullptr;
        }

        // Validate the GPU resources BEFORE reserving anything for this draw.
        // Both the bone-matrix reservations below and the command packet come
        // out of the per-frame arena, and bailing after them strands that space
        // until the frame ends — every frame, for a mesh whose resources never
        // become valid.
        const RHI::ResourceHandle vertexArrayID = vertexArray->GetRHIHandle();
        const RHI::ResourceHandle shaderRendererID = shaderToUse->GetRHIHandle();
        if (!ValidateDrawMeshResources("Renderer3D::DrawAnimatedMesh", vertexArrayID, shaderRendererID))
            return nullptr;

        // Allocate space in FrameDataBuffer for bone matrices.
        FrameDataBuffer& frameBuffer = FrameDataBufferManager::Get();
        u32 boneCount = static_cast<u32>(boneMatrices.size());
        u32 boneBufferOffset = frameBuffer.AllocateBoneMatrices(boneCount, FrameDataBuffer::BoneAllocation::GrowDuringGather);
        if (boneBufferOffset == UINT32_MAX)
        {
            OLO_CORE_ERROR("Renderer3D::DrawAnimatedMesh: Failed to allocate bone buffer space");
            return nullptr;
        }
        frameBuffer.WriteBoneMatrices(boneBufferOffset, boneMatrices.data(), boneCount);

        // Previous-frame bones: the skinned shader variants (PBR_GBuffer_Skinned
        // in Deferred, PBR_MultiLight_Skinned in Forward/Forward+) bind a
        // parallel PrevBoneMatrices UBO at binding 31 and use it to emit per-
        // bone velocity alongside u_PrevModel. When the caller doesn't provide
        // a prev pose, CommandDispatch::UploadBoneMatrices aliases the current
        // palette into the prev UBO so the shader always reads valid data and
        // the resulting bone-motion term is zero.
        u32 prevBoneBufferOffset = UINT32_MAX;
        const bool wantPrevStream = !prevBoneMatrices.empty() &&
                                    prevBoneMatrices.size() == boneMatrices.size();
        if (wantPrevStream)
        {
            u32 prevOffset = frameBuffer.AllocateBoneMatrices(boneCount, FrameDataBuffer::BoneAllocation::GrowDuringGather);
            if (prevOffset != UINT32_MAX)
            {
                frameBuffer.WriteBoneMatrices(prevOffset, prevBoneMatrices.data(), boneCount);
                prevBoneBufferOffset = prevOffset;
            }
            // Else: fall back to aliasing current (no spare FDB space this frame).
        }

        // Create POD command.
        CommandPacket* packet = overlayRoute
                                    ? CreateForwardOverlayDrawCall<DrawMeshCommand>()
                                    : CreateDrawCall<DrawMeshCommand>();
        if (!packet)
            return nullptr;
        auto* cmd = packet->GetCommandData<DrawMeshCommand>();
        cmd->header.type = CommandType::DrawMesh;

        // Store asset handles and renderer IDs (POD).
        cmd->meshHandle = mesh->GetHandle();
        cmd->vertexArrayID = vertexArrayID;
        cmd->indexCount = mesh->GetIndexCount();
        cmd->baseIndex = mesh->GetBaseIndex();
        // CrowdIndividual still owns the unresolved member pose until its
        // migration. Ordinary skinned draws have no per-entity fallback.
        if (member)
        {
            cmd->transform = modelMatrix;
            cmd->prevTransform = member->PrevTransform;
            cmd->color = member->Color;
            cmd->custom = member->Custom;
            cmd->lightmapScaleOffset = member->LightmapScaleOffset;
        }
        else
            cmd->SetStaticTransform(modelMatrix);
        cmd->shaderHandle = shaderToUse->GetHandle();

        // Material data via table.
        cmd->materialDataIndex = FrameDataBufferManager::Get().AllocateMaterialData(
            CreatePODMaterialDataForMaterial(material, shaderRendererID));

        // Render state via table.
        cmd->renderStateIndex = FrameDataBufferManager::Get().AllocateRenderState(
            CreatePODRenderStateForMaterial(material, MirrorsWinding(modelMatrix)));

        // Animation support - store offset/count into FrameDataBuffer.
        cmd->isAnimatedMesh = true;
        cmd->boneBufferOffset = boneBufferOffset;
        cmd->prevBoneBufferOffset = prevBoneBufferOffset;
        cmd->boneCount = boneCount;

        // The canonical record this animated submesh was staged as (#1228).
        cmd->gpuSceneDrawLink = gpuSceneDrawLink;

        // Entity ID for picking.
        cmd->entityID = entityID;

        if (static bool s_LoggedBoneMatrices = false; !s_LoggedBoneMatrices && !boneMatrices.empty())
        {
            OLO_CORE_INFO("DrawAnimatedMesh: Storing {} bone matrices at offset {} in FrameDataBuffer", boneCount, boneBufferOffset);
            s_LoggedBoneMatrices = true;
        }

        packet->SetCommandType(cmd->header.type);
        packet->SetDispatchFunction(CommandDispatch::GetDispatchFunction(cmd->header.type));

        // Set sort key for animated mesh commands.
        PacketMetadata metadata = packet->GetMetadata();
        u32 shaderID = shaderRendererID.Index & 0xFFFF;
        u32 materialID = ComputeMaterialID(material);
        u32 depth = ComputeDepthForSortKey(modelMatrix);
        if (material.GetFlag(MaterialFlag::Blend))
            metadata.m_SortKey = DrawKey::CreateTransparent(0, ViewLayerType::ThreeD, shaderID, materialID, depth);
        else
            metadata.m_SortKey = DrawKey::CreateOpaque(0, ViewLayerType::ThreeD, shaderID, materialID, depth);
        metadata.m_IsStatic = isStatic;
        metadata.m_DebugName = GetMeshDebugName(mesh);
        packet->SetMetadata(metadata);
        if (member)
            RendererProfiler::GetInstance().RecordAnimatedSubmission(1u, 0.0);

        if (overlayRoute)
        {
            // Route the packet to the overlay bucket so it renders after
            // DeferredLightingPass composites the G-Buffer. Return nullptr
            // so the caller's SubmitPacket(packet) is a no-op.
            SubmitForwardOverlayPacket(packet);
            return nullptr;
        }

        return packet;
    }

    u32 Renderer3D::SubmitMeshesParallel(std::span<const MeshSubmitDesc> meshes,
                                         i32 minBatchSize)
    {
        OLO_PROFILE_FUNCTION();

        if (meshes.empty())
        {
            return 0;
        }
        if (!s_Data.Pipeline->FrameCorePasses.Scene)
        {
            OLO_CORE_ERROR("Renderer3D::SubmitMeshesParallel: ScenePass is null!");
            return 0;
        }

        const i32 numMeshes = static_cast<i32>(meshes.size());

        // Small batches stay on the calling thread. SerialMeshSubmission keeps
        // every batch there: the two ways must produce the same packets, and the
        // lever is how the renderer state-machine harness (#1349) compares them.
        const bool onWorkers = numMeshes >= minBatchSize * 2 && !Levers::SerialMeshSubmission();
        if (onWorkers)
            BeginParallelSubmission(static_cast<u32>(numMeshes));

        // The scheduler may expose more tasks than the renderer's fixed worker
        // slots (including the calling thread). One context per slot bounds both
        // to valid allocator indices.
        struct WorkerSlot
        {
            CommandAllocator* Allocator = nullptr;
        };
        std::array<WorkerSlot, MAX_RENDER_WORKERS> slots;
        if (onWorkers)
        {
            for (u32 worker = 0; worker < MAX_RENDER_WORKERS; ++worker)
                slots[worker].Allocator = FrameResourceManager::Get().GetWorkerAllocator(worker);
        }
        const auto forEach = [&](const char* name, i32 count, const auto& body)
        {
            if (onWorkers)
            {
                ParallelForWithExistingTaskContext(name, TArrayView<WorkerSlot>(slots.data(), MAX_RENDER_WORKERS), count,
                                                   minBatchSize, body, EParallelForFlags::None);
                return;
            }
            for (i32 i = 0; i < count; ++i)
                body(slots[0], i);
        };

        // 1. Which level each mesh draws, and whether the frustum holds it.
        TArray<MeshDrawSelection> selections;
        selections.SetNum(numMeshes);
        forEach("SubmitMeshesParallel::Select", numMeshes,
                [&](WorkerSlot&, i32 index)
                {
                    const MeshSubmitDesc& desc = meshes[static_cast<sizet>(index)];
                    selections[index] = SelectMeshDraw(desc.Mesh, desc.Transform, desc.IsStatic, desc.LODGroupPtr);
                });

        // 2. The shared state, on this thread and in descriptor order: occlusion
        // verdicts, statistics, and each distinct material once. The frame tables
        // then assign the same indices whether or not workers ran.
        struct Survivor
        {
            i32 Mesh = 0;
            i32 Material = 0;
        };
        TArray<Survivor> survivors;
        survivors.Reserve(numMeshes);
        TArray<MeshDrawMaterial> materials;
        std::unordered_map<const Material*, i32> materialIndices;
        const Material* lastMaterial = nullptr;
        i32 lastMaterialIndex = 0;
        for (i32 i = 0; i < numMeshes; ++i)
        {
            const MeshSubmitDesc& desc = meshes[static_cast<sizet>(i)];
            MeshDrawSelection& selection = selections[i];
            OLO_CORE_ASSERT(desc.MaterialData, "MeshSubmitDesc without a material");
            ResolveMeshOcclusion(selection, *desc.MaterialData, desc.Transform, desc.EntityID);
            CountMeshSelection(selection);
            if (selection.Result != MeshDrawSelection::Outcome::Draw)
                continue;

            if (desc.MaterialData != lastMaterial)
            {
                lastMaterial = desc.MaterialData;
                const auto [slot, inserted] = materialIndices.try_emplace(lastMaterial, materials.Num());
                lastMaterialIndex = slot->second;
                if (inserted)
                {
                    const MeshDrawMaterial& material = materials.Add_GetRef(ResolveMeshDrawMaterial(*lastMaterial));
                    // The pass declarations' content hook (#1669). A serial packet
                    // is noted where it is submitted (SubmitRenderStreamPacket); a
                    // worker's goes straight into the bucket.
                    if (onWorkers && material.Valid)
                        NoteStreamContent(material.Stream, material.ShaderID);
                }
            }
            survivors.Add(Survivor{ i, lastMaterialIndex });
        }

        // 3. The packets. Each goes into the slot of its position, so the merge
        // keeps descriptor order whatever the scheduler did.
        TArray<CommandPacket*> packets;
        packets.SetNumZeroed(survivors.Num());
        CommandBucket* workerBucket =
            onWorkers ? &GetRenderStreamNode(RenderStreamType::Geometry)->GetCommandBucket() : nullptr;
        forEach("SubmitMeshesParallel::Build", survivors.Num(),
                [&](WorkerSlot& slot, i32 index)
                {
                    const Survivor& survivor = survivors[index];
                    const MeshSubmitDesc& desc = meshes[static_cast<sizet>(survivor.Mesh)];
                    const MeshDrawMaterial& material = materials[survivor.Material];
                    CommandPacket* packet = BuildMeshPacket(selections[survivor.Mesh], material, desc.Transform, desc.IsStatic,
                                                            desc.EntityID, desc.DrawLink, slot.Allocator);
                    packets[index] = packet;
                    if (!packet || material.Stream != RenderStreamType::Geometry)
                        return;

                    // Baked lightmap region (issue #867), patched before
                    // submission — the same shape and the same `.x > 0` gate
                    // Scene.cpp's SubmitMeshSourceClassic uses.
                    if (desc.LightmapScaleOffset.x > 0.0f)
                    {
                        packet->GetCommandData<DrawMeshCommand>()->lightmapScaleOffset = desc.LightmapScaleOffset;

                        // A LIGHTMAPPED SKIN SURFACE LOSES ITS PER-PIXEL
                        // THICKNESS ON THE DEFERRED PATH (issue #1242), because
                        // G-Buffer RT5 is holding this pixel's baked irradiance
                        // and the thickness lane is the same channel. The
                        // irradiance wins — see oloSkinPackGBufferThickness for
                        // why that is the right way round — so the transmission
                        // term reads a thickness of 0 and does not fire.
                        //
                        // REPORTED HERE because this is the only site that knows
                        // BOTH facts: the material and whether this draw carries
                        // a lightmap region. The shader cannot log, and the
                        // material-fill function cannot see the lightmap.
                        //
                        // Counted even on the forward paths, where the term
                        // actually works, because the condition is a property of
                        // the ASSET rather than of the path: the same scene
                        // switched to Deferred will silently lose the effect, and
                        // that is worth knowing before the switch rather than
                        // after. The reason's name says which path it bites.
                        // Resolve() and ReportTransmissionFallback are documented
                        // thread-safe.
                        ReportSkinDeferredLaneFallbacks(*desc.MaterialData);
                    }
                    if (workerBucket)
                        workerBucket->SubmitPacketParallel(packet, static_cast<u32>(index));
                });

        if (onWorkers)
            EndParallelSubmission();

        // 4. What is left for this thread: every packet of a serial batch, the
        // overlay packets of either, and the far-field nominations.
        u32 geometrySubmitted = 0;
        u32 built = 0;
        for (i32 index = 0; index < survivors.Num(); ++index)
        {
            CommandPacket* packet = packets[index];
            if (!packet)
                continue;
            ++built;
            const Survivor& survivor = survivors[index];
            const MeshDrawMaterial& material = materials[survivor.Material];
            if (material.Stream != RenderStreamType::Geometry)
            {
                SubmitRenderStreamPacket(material.Stream, packet);
                continue;
            }
            ++geometrySubmitted;
            const MeshSubmitDesc& desc = meshes[static_cast<sizet>(survivor.Mesh)];
            StageFarFieldCandidate(packet, selections[survivor.Mesh], material, desc.Transform, desc.IsStatic, desc.LODGroupPtr);
            if (!onWorkers)
                SubmitPacket(packet);
        }
        if (onWorkers)
            s_Data.Frame.Stats.ParallelSubmittedMeshes += built;

        return geometrySubmitted;
    }
} // namespace OloEngine
