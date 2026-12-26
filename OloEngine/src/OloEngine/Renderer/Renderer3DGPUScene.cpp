#include "OloEnginePCH.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/Renderer3D.h"

#include "OloEngine/Renderer/Crowd/CrowdCull.h"
#include "OloEngine/Renderer/GPUScene/GPUSceneFoliage.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/MountainShadeMap.h"
#include "OloEngine/Renderer/Occlusion/OcclusionQueryPool.h"
#include "OloEngine/Renderer/Occlusion/OcclusionState.h"
#include "OloEngine/Renderer/Passes/GpuPathTracerPass.h"
#include "OloEngine/Renderer/RHI/RHIDescriptorHeap.h"
#include "OloEngine/Renderer/Renderer3DInternal.h"
#include "OloEngine/Renderer/SubmeshMaterialResolve.h"
#include "OloEngine/Snow/SnowAccumulationSystem.h"
#include "OloEngine/Utils/PlatformUtils.h"
#include "OloEngine/Wind/WindSystem.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <optional>
#include <span>
#include <utility>

namespace OloEngine
{
    namespace
    {
        // A texture as the material / environment record carries it: the RHI
        // identity plus the persistent heap offset resolved for it now.
        // `heapEnabled` is read once per extraction so a disabled heap (GL
        // without OLO_RHI_BINDLESS, the default) costs no seam call per texture;
        // the offset then stays GPUSceneHeapOffsetUnresolved, which the record
        // contract documents as "bind through the slot path".
        [[nodiscard]] GPUSceneTextureRef ResolveRecordTexture(RHI::ResourceHandle handle, bool heapEnabled,
                                                              const RHI::SamplerDesc& sampler,
                                                              RHI::NullSamplerKind kind)
        {
            GPUSceneTextureRef texture{ .m_Handle = handle };
            if (handle.IsValid() && heapEnabled)
            {
                texture.m_HeapOffset = HeapBinding::ResolveRecordTextureOffset(handle, sampler, kind).Value;
            }
            return texture;
        }

        [[nodiscard]] GPUSceneTextureRef ResolveRecordTexture2D(const Ref<Texture2D>& texture, bool heapEnabled)
        {
            return ResolveRecordTexture(texture ? texture->GetRHIHandle() : RHI::NullResource, heapEnabled,
                                        HeapBinding::MaterialTexture2DSampler(), RHI::NullSamplerKind::Texture2D);
        }

        // Material -> record input, field for field the same reads as
        // CreatePODMaterialDataForMaterial, minus the global-IBL fallback: the
        // IBL trio is environment data (GPUSceneEnvironment), not material data.
        [[nodiscard]] GPUSceneMaterialInput BuildMaterialInput(const Material& material, bool heapEnabled)
        {
            GPUSceneMaterialInput input;
            input.m_BaseColorFactor = material.GetBaseColorFactor();
            input.m_EmissiveFactor = material.GetEmissiveFactor();
            input.m_MetallicFactor = material.GetMetallicFactor();
            input.m_RoughnessFactor = material.GetRoughnessFactor();
            input.m_NormalScale = material.GetNormalScale();
            input.m_OcclusionStrength = material.GetOcclusionStrength();
            input.m_AlphaCutoff = material.GetAlphaCutoff();
            input.m_AlphaMode = static_cast<u32>(std::to_underlying(material.GetAlphaMode()));
            // Material kind + skin profile (issue #1231). Resolved through the
            // same table the per-draw path uses, so an instance's record and its
            // UBO cannot name different profiles for one material; non-skin
            // materials never consult it and keep kSkinProfileSlotNone.
            input.m_MaterialKind = static_cast<u32>(std::to_underlying(material.GetMaterialKind()));
            if (material.GetMaterialKind() == MaterialKind::Skin)
            {
                input.m_SkinProfileSlot = Renderer3D::GetSkinProfileTable().Resolve(material.GetSkinProfileHandle()).Slot;
            }

            u32 flags = 0;
            if (material.GetFlag(MaterialFlag::TwoSided))
            {
                flags |= GPUSceneMaterialFlagTwoSided;
            }
            if (material.GetFlag(MaterialFlag::Blend))
            {
                flags |= GPUSceneMaterialFlagBlend;
            }
            if (material.GetFlag(MaterialFlag::DepthTest))
            {
                flags |= GPUSceneMaterialFlagDepthTest;
            }
            if (material.GetFlag(MaterialFlag::DisableShadowCasting))
            {
                flags |= GPUSceneMaterialFlagDisableShadowCasting;
            }
            if (const WetSurface wet = material.GetWetSurface(); wet != WetSurface::Sealed)
            {
                flags |= wet == WetSurface::Soaking ? GPUSceneMaterialFlagSoaksRain : GPUSceneMaterialFlagStonyInRain;
            }
            if (material.IsIBLEnabled())
            {
                flags |= GPUSceneMaterialFlagIBL;
            }
            if (material.IsTransmissive())
                flags |= GPUSceneMaterialFlagTransmission;
            const auto markSingleLevel = [&flags](const Ref<Texture2D>& texture, GPUSceneMaterialFlag bit)
            {
                if (texture && texture->GetMipLevelCount() <= 1u)
                    flags |= bit;
            };
            markSingleLevel(material.GetAlbedoMap(), GPUSceneMaterialFlagAlbedoSingleLevel);
            markSingleLevel(material.GetMetallicRoughnessMap(), GPUSceneMaterialFlagMetallicRoughnessSingleLevel);
            markSingleLevel(material.GetNormalMap(), GPUSceneMaterialFlagNormalSingleLevel);
            markSingleLevel(material.GetAOMap(), GPUSceneMaterialFlagOcclusionSingleLevel);
            markSingleLevel(material.GetEmissiveMap(), GPUSceneMaterialFlagEmissiveSingleLevel);
            input.m_Flags = flags;

            input.m_Albedo = ResolveRecordTexture2D(material.GetAlbedoMap(), heapEnabled);
            input.m_MetallicRoughness = ResolveRecordTexture2D(material.GetMetallicRoughnessMap(), heapEnabled);
            input.m_Normal = ResolveRecordTexture2D(material.GetNormalMap(), heapEnabled);
            input.m_Occlusion = ResolveRecordTexture2D(material.GetAOMap(), heapEnabled);
            input.m_Emissive = ResolveRecordTexture2D(material.GetEmissiveMap(), heapEnabled);
            return input;
        }

        // The owner half of an Imported material key: the mesh source's asset
        // handle when the source is an asset (a GPU rebuild keeps it), else the
        // vertex-buffer identity the geometry key already uses (procedural
        // sources). Zero when the source has neither: such a source is not
        // extractable at all (ExtractGPUSceneMesh rejects it) and gets no
        // record rather than a made-up identity.
        [[nodiscard]] u64 ImportedMaterialOwner(const Ref<MeshSource>& meshSource)
        {
            if (const auto assetId = static_cast<u64>(meshSource->GetHandle()); assetId != 0)
            {
                return assetId;
            }
            const Ref<VertexBuffer>& vertexBuffer = meshSource->GetVertexBuffer();
            const RHI::ResourceHandle vertexHandle = vertexBuffer ? vertexBuffer->GetRHIHandle() : RHI::NullResource;
            return vertexHandle.IsValid() ? RHI::HashKey(vertexHandle) : 0;
        }

        // The triangle range one geometry record names, resolved down to the
        // two GPU buffers and the sub-range inside them. Shared by the classic
        // submesh path and the virtual-geometry ray-tracing proxy (issue
        // #1144) so there is ONE spelling of the geometry/instance key pair and
        // of the record inputs — two transcriptions of this would be free to
        // disagree about, say, whether the submesh index belongs in the key,
        // and the symptom would be two records aliasing one slot.
        struct StagedGeometry
        {
            RHI::ResourceHandle m_VertexHandle;
            RHI::ResourceHandle m_IndexHandle;
            u64 m_VertexAddress = 0;
            u64 m_IndexAddress = 0;
            u32 m_SubRange = 0; // the key's third component (submesh / part index)
            u32 m_FirstIndex = 0;
            u32 m_IndexCount = 0;
            i32 m_BaseVertex = 0;
            u32 m_VertexCount = 0;
            // GPUSceneGeometryFlag bits the caller owns. The encoder adds
            // Active; today the only caller-set bit is Deformed (issue #1229).
            u32 m_Flags = 0;
        };

        // The one spelling of a geometry key: the extraction that stages a
        // record and a later view of the frame that only names it (ADR 0026)
        // must agree on it, or the link resolves to nothing.
        [[nodiscard]] GPUSceneGeometryKey MakeGeometryKey(RHI::ResourceHandle vertexHandle,
                                                          RHI::ResourceHandle indexHandle, u32 subRange)
        {
            return GPUSceneGeometryKey{
                .m_VertexBuffer = RHI::HashKey(vertexHandle),
                .m_IndexBuffer = RHI::HashKey(indexHandle),
                .m_SubmeshIndex = subRange,
            };
        }

        [[nodiscard]] GPUSceneGeometryKey StageGeometry(GPUScene& scene, const StagedGeometry& geometry)
        {
            const GPUSceneGeometryKey geometryKey =
                MakeGeometryKey(geometry.m_VertexHandle, geometry.m_IndexHandle, geometry.m_SubRange);
            scene.ExtractGeometry(geometryKey,
                                  GPUSceneGeometryInput{
                                      .m_VertexBuffer = geometry.m_VertexHandle,
                                      .m_IndexBuffer = geometry.m_IndexHandle,
                                      .m_VertexAddress = geometry.m_VertexAddress,
                                      .m_IndexAddress = geometry.m_IndexAddress,
                                      .m_VertexFormat = std::to_underlying(GPUSceneVertexFormat::OloVertex),
                                      .m_IndexFormat = std::to_underlying(GPUSceneIndexFormat::UInt32),
                                      .m_FirstIndex = geometry.m_FirstIndex,
                                      .m_IndexCount = geometry.m_IndexCount,
                                      .m_BaseVertex = geometry.m_BaseVertex,
                                      .m_VertexCount = geometry.m_VertexCount,
                                      .m_Flags = geometry.m_Flags,
                                  });
            return geometryKey;
        }

        [[nodiscard]] std::optional<GPUSceneGeometryKey> StageCrowdProxy(GPUScene& scene, const Ref<MeshSource>& source, u32 part)
        {
            if (!source || !source->GetVertexArray() || part >= static_cast<u32>(source->GetSubmeshes().Num()))
                return std::nullopt;
            const auto& vertices = source->GetVertexBuffer();
            const auto& indices = source->GetIndexBuffer();
            if (!vertices || !indices || !vertices->GetRHIHandle().IsValid() || !indices->GetRHIHandle().IsValid())
                return std::nullopt;
            const auto& submesh = source->GetSubmeshes()[part];
            return StageGeometry(scene, {
                                            .m_VertexHandle = vertices->GetRHIHandle(),
                                            .m_IndexHandle = indices->GetRHIHandle(),
                                            .m_VertexAddress = vertices->GetDeviceAddress(),
                                            .m_IndexAddress = indices->GetDeviceAddress(),
                                            .m_SubRange = part,
                                            .m_FirstIndex = submesh.m_BaseIndex,
                                            .m_IndexCount = submesh.m_IndexCount,
                                            .m_BaseVertex = static_cast<i32>(submesh.m_BaseVertex),
                                            .m_VertexCount = submesh.m_VertexCount,
                                        });
        }

        // Stages one geometry + one instance record and hands back the instance
        // key, which is the only thing a caller needs afterwards (to append a
        // draw link, or to do nothing at all).
        [[nodiscard]] GPUSceneInstanceKey StageGeometryAndInstance(GPUScene& scene, u64 stableEntityId,
                                                                   u64 stableInstanceId,
                                                                   const StagedGeometry& geometry,
                                                                   const glm::mat4& worldTransform,
                                                                   const GPUSceneMaterialKey& materialKey,
                                                                   u32 visibilityMask,
                                                                   const GPUSceneAnimatedSurface& animated,
                                                                   const glm::vec3& tint = glm::vec3(1.0f))
        {
            const auto geometryKey = StageGeometry(scene, geometry);
            const GPUSceneInstanceKey instanceKey{
                .m_EntityId = stableEntityId,
                .m_Geometry = geometryKey,
                .m_InstanceId = stableInstanceId,
            };
            scene.ExtractInstance(
                instanceKey,
                GPUSceneInstanceInput{
                    .m_WorldTransform = worldTransform,
                    .m_Material = materialKey,
                    .m_VisibilityMask = visibilityMask,
                    // The Animated bit is set HERE, from the caller's own
                    // statement, and never inferred from the revisions being
                    // non-zero (issue #1228). A rigid instance and an animated
                    // one on its very first frame both carry 0/0, so inference
                    // would classify every newly spawned character as rigid for
                    // one frame — and the flag is what a consumer tests before
                    // trusting the lanes at all.
                    .m_Flags = animated.m_IsAnimated ? GPUSceneInstanceFlagAnimated : 0u,
                    .m_DeformationRevision = animated.m_DeformationRevision,
                    .m_PrevDeformationRevision = animated.m_PrevDeformationRevision,
                    .m_DeformationResetCause = animated.m_ResetCause,
                    .m_DeformedContentRevision = animated.m_DeformedContentRevision,
                    .m_Tint = tint,
                });
            return instanceKey;
        }
    } // namespace

    void Renderer3D::BeginGPUSceneExtraction(u64 ownerToken)
    {
        OLO_CORE_ASSERT(!s_Data.Frame.GPUSceneExtractionActive,
                        "Renderer3D::BeginGPUSceneExtraction called twice before EndScene");
        // The link table is per view frame and indices into it are handed to
        // draw packets, so it is cleared here and nowhere else: a stale entry
        // would give this frame's draw another frame's, or another view's,
        // record.
        s_Data.Frame.FoliageParents.Reset();
        s_Data.Frame.PendingInstanceCulls.Reset();
        s_Data.Frame.GPUSceneDrawLinks.Reset();
        s_Data.Frame.GPUSceneDrawLinksResolved = false;
        s_Data.Frame.GPUSceneLinkedDraws = 0;
        s_Data.Frame.GPUSceneUnlinkedDraws = 0;

        // The scene is extracted once per physical frame (ADR 0026). A later
        // view of the frame stages nothing: the records, the deformed streams,
        // the vegetation and groom proxies and the path tracer's tables are
        // the frame's, already committed, and a second extraction would rotate
        // every instance's previous transform onto this frame's. It links its
        // draws to the committed records instead (ExtractGPUSceneMesh).
        auto& frame = s_Data.PhysicalFrame;
        if (frame.SceneExtracted && !Levers::FaultAdvanceWorldEveryView())
        {
            frame.LinkingDraws = frame.SceneOwnerToken == ownerToken;
            if (!frame.LinkingDraws && !frame.ReportedForeignScene)
            {
                frame.ReportedForeignScene = true;
                OLO_CORE_ERROR("Renderer3D: a second scene (token {}) rendered a view in the physical frame scene {} "
                               "extracted. Its draws are not linked to GPU Scene records and ray-traced effects in "
                               "that view trace the first scene; render one scene per BeginFrame / EndFrame bracket.",
                               ownerToken, frame.SceneOwnerToken);
            }
            return;
        }
        frame.SceneOwnerToken = ownerToken;

        // Before anything is extracted, so every producer of this frame and the
        // acceleration-structure build act on one answer (#2167). An armed shadow
        // tier joins it when the lights are gathered, still before any of them
        // (SetRayTracedShadowLightRequests).
        s_Data.RayTracingDemand = ResolveRayTracingDemand();

        s_Data.SceneGPU.BeginExtraction(ownerToken, s_Data.View.RenderOrigin);
        s_Data.Frame.GPUSceneExtractionActive = true;
        // The deformed-vertex producer (#1229) rides the same extraction: every
        // animated submission asks it for a stream while staging, and the
        // dispatches it queues are recorded by SkeletalDeformPass once the
        // graph runs. The frame number is GPU Scene's own, so "not offered this
        // frame" means the same thing on both sides and a surface whose entity
        // died is retired by both on the same frame.
        s_Data.DeformedSurfaces.BeginFrame();
        s_Data.VegetationSurfaces.BeginFrame();
        // The path tracer's area-light gather (#1055) rides the same
        // extraction; it costs nothing while the tracer is off or its shader
        // never loaded, which is the state every CI runner is in. Keyed on the
        // PASS having a shader, not on the device query: a shader that failed
        // to compile, or OLO_VULKAN_NO_RAY_TRACING=1 on a capable device, would
        // otherwise build a table every frame that nothing reads.
        //
        // Any view's wish, not only this one's (ADR 0026): the frame is
        // extracted once, by its primary view, and a later view that traces
        // paths reads the tables this extraction fills.
        const GpuPathTracerPass* pathTracer = GetGpuPathTracerPass();
        bool anyViewTracesPaths = false;
        bool anyViewSamplesTextures = false;
        ForEachViewResident([&anyViewTracesPaths, &anyViewSamplesTextures](const RendererViewResident& view)
                            {
                                const auto& tracer = view.PostProcess.GpuPathTracer;
                                anyViewTracesPaths = anyViewTracesPaths || tracer.Enabled;
                                anyViewSamplesTextures = anyViewSamplesTextures || (tracer.Enabled && tracer.SampleTextures); });
        const bool gatherForPathTracer = anyViewTracesPaths && pathTracer != nullptr && pathTracer->IsShaderLoaded();
        s_Data.PathTracerEmissive.BeginFrame(s_Data.View.RenderOrigin, gatherForPathTracer);
        s_Data.PathTracerMaterialTextures.BeginFrame(gatherForPathTracer && anyViewSamplesTextures);
    }

    GPUSceneMaterialKey Renderer3D::ResolveGPUSceneMaterialKey(const Material* overrideMaterial, u64 stableEntityId,
                                                               const Ref<MeshSource>& meshSource,
                                                               const Material* importedMaterial, u32 importedSlot,
                                                               GPUSceneMaterialOverrideLane overrideLane)
    {
        return ResolveGPUSceneMaterialKey(overrideMaterial, nullptr, stableEntityId, meshSource, importedMaterial,
                                          importedSlot, overrideLane);
    }

    GPUSceneMaterialKey Renderer3D::ResolveGPUSceneMaterialKey(const Material* overrideMaterial,
                                                               const Material* patchedMaterial, u64 stableEntityId,
                                                               const Ref<MeshSource>& meshSource,
                                                               const Material* importedMaterial, u32 importedSlot,
                                                               GPUSceneMaterialOverrideLane overrideLane)
    {
        // The same decision that picks the material the draw shades with
        // (SubmeshMaterialResolve.h), so the key cannot name one source while
        // the draw uses another.
        switch (ResolveSubmeshMaterialOrigin(overrideMaterial, patchedMaterial, importedMaterial))
        {
            case SubmeshMaterialOrigin::Override:
                return GPUSceneMaterialKey{
                    .m_Owner = stableEntityId,
                    .m_Slot = std::to_underlying(overrideLane),
                    .m_Source = std::to_underlying(GPUSceneMaterialSource::EntityOverride),
                };
            case SubmeshMaterialOrigin::Patched:
                // Per entity AND per slot (issue #1533): the patched copy belongs
                // to this entity alone, and two patched slots of one entity are
                // two different materials.
                return GPUSceneMaterialKey{
                    .m_Owner = stableEntityId,
                    .m_Slot = importedSlot,
                    .m_Source = std::to_underlying(GPUSceneMaterialSource::EntityPatch),
                };
            case SubmeshMaterialOrigin::Imported:
            {
                const u64 owner = meshSource ? ImportedMaterialOwner(meshSource) : 0;
                return GPUSceneMaterialKey{
                    .m_Owner = owner,
                    .m_Slot = importedSlot,
                    .m_Source = std::to_underlying(owner != 0 ? GPUSceneMaterialSource::Imported
                                                              : GPUSceneMaterialSource::Unresolvable),
                };
            }
            case SubmeshMaterialOrigin::Default:
            default:
                break;
        }
        return GPUSceneMaterialKey{
            .m_Owner = 0,
            .m_Slot = 0,
            .m_Source = std::to_underlying(GPUSceneMaterialSource::Default),
        };
    }

    GPUSceneMaterialKey Renderer3D::ResolveGPUSceneMaterialKey(const Material* overrideMaterial, u64 stableEntityId,
                                                               const Ref<MeshSource>& meshSource, u32 submeshIndex,
                                                               GPUSceneMaterialOverrideLane overrideLane)
    {
        // The mesh source IS the material table on this path: the submesh's
        // m_MaterialIndex addresses the source's own imported materials. A
        // ModelComponent keeps its table on the Model instead, which is why the
        // overload above takes the imported material and its slot explicitly
        // (issue #1065) rather than each path re-deriving them.
        const Material* imported =
            meshSource ? meshSource->GetImportedMaterialPtrForSubmesh(submeshIndex) : nullptr;
        const u32 slot = (meshSource && submeshIndex < static_cast<u32>(meshSource->GetSubmeshes().Num()))
                             ? meshSource->GetSubmeshes()[static_cast<i32>(submeshIndex)].m_MaterialIndex
                             : 0u;
        return ResolveGPUSceneMaterialKey(overrideMaterial, stableEntityId, meshSource, imported, slot, overrideLane);
    }

    void Renderer3D::ExtractGPUSceneMaterial(const GPUSceneMaterialKey& key, const Material& material)
    {
        // The path tracer's gather learns HERE, where the Material is in hand,
        // which keys emit; its QueueSubmesh drops every other key. Before the
        // staged-already return: the note is per frame, the staging may not be.
        if (s_Data.Frame.GPUSceneExtractionActive)
        {
            const glm::vec3 emissive(material.GetEmissiveFactor());
            if (std::max({ emissive.x, emissive.y, emissive.z }) > 0.0f)
                s_Data.PathTracerEmissive.NoteEmissiveMaterial(key);
        }

        if (!s_Data.Frame.GPUSceneExtractionActive ||
            key.m_Source == std::to_underlying(GPUSceneMaterialSource::Unresolvable) ||
            s_Data.SceneGPU.IsMaterialStaged(key))
        {
            return;
        }
        s_Data.SceneGPU.ExtractMaterial(key, BuildMaterialInput(material, RHI::DescriptorHeap::Get().IsEnabled()));
    }

    void Renderer3D::StageVirtualSourceRanges(u64 stableEntityId, AssetHandle mesh, const MeshSource& source,
                                              const glm::mat4& worldTransform)
    {
        const auto& parts = source.GetSubmeshes();
        const u32 count = parts.IsEmpty() ? 1u : static_cast<u32>(parts.Num());
        for (u32 i = 0; i < count; ++i)
        {
            const u32 indices = parts.IsEmpty() ? static_cast<u32>(source.GetIndices().Num()) : parts[i].m_IndexCount;
            if (indices >= 3 && indices % 3 == 0)
            {
                const auto geometry = GPUSceneRasterGeometry::VirtualTriangles(static_cast<u64>(mesh), i, indices / 3);
                (void)ExtractGPUSceneRasterGeometry(stableEntityId, geometry, worldTransform, GPUSceneDrawLinkRequest::None);
            }
        }
    }

    u32 Renderer3D::ExtractGPUSceneRasterGeometry(u64 stableEntityId, const GPUSceneRasterGeometry& geometry,
                                                  const glm::mat4& worldTransform, GPUSceneDrawLinkRequest linkRequest)
    {
        const GPUSceneInstanceKey key{ .m_EntityId = stableEntityId, .m_Geometry = geometry.m_Key };
        if (s_Data.Frame.GPUSceneExtractionActive)
        {
            s_Data.SceneGPU.ExtractGeometry(geometry.m_Key, geometry.m_Input);
            // These passes bind their own material. Never alias the default
            // indexed-mesh material just because its key is all zeros.
            s_Data.SceneGPU.ExtractInstance(key, GPUSceneInstanceInput{
                                                     .m_WorldTransform = worldTransform,
                                                     .m_Material = { .m_Source = std::to_underlying(GPUSceneMaterialSource::Unresolvable) } });
        }
        else if (!s_Data.PhysicalFrame.LinkingDraws)
        {
            return GPUSceneDrawLinkNone;
        }

        if (linkRequest == GPUSceneDrawLinkRequest::None)
        {
            return GPUSceneDrawLinkNone;
        }

        // Later views share the committed record without advancing history.
        const auto link = static_cast<u32>(s_Data.Frame.GPUSceneDrawLinks.Num());
        s_Data.Frame.GPUSceneDrawLinks.Add(GPUSceneDrawLink{ .m_InstanceKey = key });
        return link;
    }

    void Renderer3D::ExtractGPUSceneCrowdPart(u64 owner, u32 part, const GPUSceneMaterialKey& material, u32 visibilityMask,
                                              std::span<const InstanceData> members, std::span<const u32> proxyIndices,
                                              std::span<const Ref<MeshSource>> proxies)
    {
        // One record per member and body part: the busy KESTREL crowd is 213,130
        // of them a frame, and only rays read them (#2167).
        if (!WantsRayTracingRecords())
            return;

        // Two rigid tiers, including both endpoints of each clip. Resolve
        // buffers, addresses and geometry once per occupied cohort. Keep the
        // original member order for emissive sampling and last-write wins.
        std::array<bool, CrowdProxyCount> visited{};
        std::array<std::optional<GPUSceneGeometryKey>, CrowdProxyCount> geometry{};
        auto& scene = s_Data.SceneGPU;
        const bool gathering = s_Data.PathTracerEmissive.IsGathering();
        for (sizet row = 0; row < std::min(members.size(), proxyIndices.size()); ++row)
        {
            const u32 index = proxyIndices[row];
            if (index >= proxies.size() || index >= geometry.size())
                continue;
            if (!visited[index])
            {
                geometry[index] = StageCrowdProxy(scene, proxies[index], part);
                visited[index] = true;
            }
            if (gathering && geometry[index])
                s_Data.PathTracerEmissive.QueueSubmesh(proxies[index], part, members[row].Transform, material);
        }
        scene.ExtractRigidInstances(owner, material, visibilityMask, members, proxyIndices, geometry);
    }

    u32 Renderer3D::ExtractGPUSceneMesh(u64 stableEntityId, u64 stableInstanceId,
                                        const Ref<MeshSource>& meshSource, u32 submeshIndex,
                                        const glm::mat4& worldTransform, const GPUSceneMaterialKey& materialKey,
                                        GPUSceneDrawLinkRequest linkRequest,
                                        const GPUSceneAnimatedSurface& animatedSurface,
                                        const glm::vec3& tint, u32 visibilityMask)
    {
        if (!s_Data.Frame.GPUSceneExtractionActive)
        {
            // A later view of a physical frame (ADR 0026): the record this
            // submesh would stage was committed by the frame's extraction, so
            // name it by the same key and let EndScene resolve the link. A key
            // the extraction never staged (a mesh only this view submits, a
            // surface refused there) resolves to nothing and the draw keeps
            // the data it assembled itself, counted as unlinked.
            if (s_Data.PhysicalFrame.LinkingDraws && linkRequest != GPUSceneDrawLinkRequest::None && meshSource &&
                submeshIndex < static_cast<u32>(meshSource->GetSubmeshes().Num()))
            {
                const Ref<VertexBuffer>& restVertices = meshSource->GetVertexBuffer();
                const Ref<IndexBuffer>& indices = meshSource->GetIndexBuffer();
                if (restVertices && indices && restVertices->GetRHIHandle().IsValid() &&
                    indices->GetRHIHandle().IsValid())
                {
                    RHI::ResourceHandle vertexHandle = restVertices->GetRHIHandle();
                    if (animatedSurface.m_IsAnimated)
                    {
                        const RayTracing::DeformedSurfaceBinding deformed = s_Data.DeformedSurfaces.FindResident(
                            RayTracing::DeformedSurfaceKey{ .EntityId = stableEntityId,
                                                            .RestVertexBuffer = RHI::HashKey(vertexHandle),
                                                            .InstanceId = stableInstanceId });
                        if (deformed.IsValid())
                            vertexHandle = deformed.Handle;
                    }
                    const auto link = static_cast<u32>(s_Data.Frame.GPUSceneDrawLinks.Num());
                    s_Data.Frame.GPUSceneDrawLinks.Add(GPUSceneDrawLink{
                        .m_InstanceKey = GPUSceneInstanceKey{
                            .m_EntityId = stableEntityId,
                            .m_Geometry = MakeGeometryKey(vertexHandle, indices->GetRHIHandle(), submeshIndex),
                            .m_InstanceId = stableInstanceId,
                        } });
                    return link;
                }
            }
            // Not a rejection: nobody is extracting, so there is nothing to
            // count. Every branch BELOW this one is a rejection and reports
            // itself (issue #1065) — a caller that offers geometry the records
            // cannot take must not be able to make it vanish silently.
            return GPUSceneDrawLinkNone;
        }

        if (!meshSource || !meshSource->GetVertexArray() ||
            submeshIndex >= static_cast<u32>(meshSource->GetSubmeshes().Num()))
        {
            s_Data.SceneGPU.ReportUnsupported(GPUSceneUnsupportedCategory::NotExtractable);
            return GPUSceneDrawLinkNone;
        }

        const Ref<VertexBuffer>& vertexBuffer = meshSource->GetVertexBuffer();
        const Ref<IndexBuffer>& indexBuffer = meshSource->GetIndexBuffer();
        if (!vertexBuffer || !indexBuffer)
        {
            s_Data.SceneGPU.ReportUnsupported(GPUSceneUnsupportedCategory::NotExtractable);
            return GPUSceneDrawLinkNone;
        }

        const RHI::ResourceHandle vertexHandle = vertexBuffer->GetRHIHandle();
        const RHI::ResourceHandle indexHandle = indexBuffer->GetRHIHandle();
        if (!vertexHandle.IsValid() || !indexHandle.IsValid())
        {
            s_Data.SceneGPU.ReportUnsupported(GPUSceneUnsupportedCategory::NotExtractable);
            return GPUSceneDrawLinkNone;
        }

        const Submesh& submesh = meshSource->GetSubmeshes()[static_cast<i32>(submeshIndex)];

        // Issue #1229: an animated surface's record describes its DEFORMED
        // stream, not the rest surface the asset owns.
        //
        // The substitution is one field — the vertex handle and its address —
        // and that is the whole reason the design fits here rather than in a
        // second scene. Everything downstream of the record follows that field:
        // the BLAS build reads it, and so do the hit shaders' triangle fetch
        // and the alpha-cutout confirmation, so pointing it at the deformed
        // buffer moves traversal, shading and masking together and needs no
        // shader change anywhere.
        //
        // The KEY moves with it, and that is load-bearing rather than
        // incidental. A geometry key is (vertex buffer, index buffer, submesh);
        // a deformed buffer belongs to exactly one entity, so two characters
        // sharing a skinned mesh now get two records and therefore two BLASes,
        // holding their own poses. Sharing one record — which is what the rest
        // buffer gave them — is the thing that makes a per-geometry BLAS wrong
        // for deforming geometry.
        //
        // The RASTER path is untouched by all of this: nothing outside the ray
        // tracer reads a geometry record's vertex address, and the draw still
        // binds the mesh's own vertex array and skins in the vertex stage. On
        // OpenGL, and on any device without ray tracing, Acquire refuses
        // everything and the record staged here is byte-for-byte the record
        // staged before this issue.
        // Only an animated submission can have a deformed stream, and this
        // function runs for every submesh of every mesh in the scene — rigid
        // geometry outnumbers animated by orders of magnitude in any real level.
        // Acquire refuses a rigid caller on its first line anyway; skipping it
        // here also skips hashing the buffer handle and building the span to ask
        // a question whose answer is already known.
        RayTracing::DeformedSurfaceBinding deformed{};
        if (animatedSurface.m_IsAnimated)
        {
            const RayTracing::DeformedSurfaceKey deformedKey{
                .EntityId = stableEntityId,
                .RestVertexBuffer = RHI::HashKey(vertexHandle),
                .InstanceId = stableInstanceId,
            };
            const std::span<const glm::mat4> bonePalette{
                animatedSurface.m_BonePalette,
                animatedSurface.m_BonePalette != nullptr ? animatedSurface.m_BoneCount : 0u
            };
            deformed = s_Data.DeformedSurfaces.Acquire(deformedKey, animatedSurface.m_IsAnimated, meshSource,
                                                       bonePalette, animatedSurface.m_MorphStateHash);
        }
        const u64 morphRevision = animatedSurface.m_IsAnimated ? 0u : meshSource->GetMorphWriteRevision();
        const bool cpuMorphDeformed = morphRevision != 0u;
        const bool useDeformed = deformed.IsValid();
        // The producer's answer, not the caller's: only the cache knows whether
        // it actually rewrote this surface's vertices, and that is what the
        // acceleration-structure policy compares. Rigid crowd members share
        // their owner's overlay and revision. Other entities have their own
        // vertex buffers, so the geometry key keeps their refits independent.
        GPUSceneAnimatedSurface resolvedAnimated = animatedSurface;
        if (cpuMorphDeformed)
        {
            // Keep bone history off. Reserve zero for an unwritten stream
            // without repeating revision 1 on consecutive writes at wrap.
            resolvedAnimated.m_DeformedContentRevision = static_cast<u32>((morphRevision - 1u) % std::numeric_limits<u32>::max()) + 1u;
        }
        else
        {
            resolvedAnimated.m_DeformedContentRevision = deformed.ContentRevision;
        }

        const GPUSceneInstanceKey instanceKey =
            StageGeometryAndInstance(s_Data.SceneGPU, stableEntityId, stableInstanceId,
                                     StagedGeometry{
                                         .m_VertexHandle = useDeformed ? deformed.Handle : vertexHandle,
                                         .m_IndexHandle = indexHandle,
                                         .m_VertexAddress = useDeformed ? deformed.DeviceAddress
                                                                        : vertexBuffer->GetDeviceAddress(),
                                         .m_IndexAddress = indexBuffer->GetDeviceAddress(),
                                         .m_SubRange = submeshIndex,
                                         .m_FirstIndex = submesh.m_BaseIndex,
                                         .m_IndexCount = submesh.m_IndexCount,
                                         .m_BaseVertex = static_cast<i32>(submesh.m_BaseVertex),
                                         .m_VertexCount = submesh.m_VertexCount,
                                         .m_Flags = (useDeformed || cpuMorphDeformed) ? GPUSceneGeometryFlagDeformed : 0u,
                                     },
                                     worldTransform, materialKey, visibilityMask,
                                     resolvedAnimated, tint);
        // Queued, not walked: the material record this submesh emits with does
        // not exist until the commit at EndScene, where the table resolves it.
        s_Data.PathTracerEmissive.QueueSubmesh(meshSource, submeshIndex, worldTransform, materialKey);

        if (linkRequest == GPUSceneDrawLinkRequest::None)
        {
            // The record is still extracted — RT and diagnostics see the
            // geometry — but nothing will resolve a link for it.
            return GPUSceneDrawLinkNone;
        }

        // The link is appended AFTER staging succeeded, so an index always
        // names a key the registry was actually asked to commit.
        const auto link = static_cast<u32>(s_Data.Frame.GPUSceneDrawLinks.Num());
        s_Data.Frame.GPUSceneDrawLinks.Add(GPUSceneDrawLink{ .m_InstanceKey = instanceKey });
        return link;
    }

    void Renderer3D::BeginGPUSceneStaticGroup(u64 stableEntityId)
    {
        if (s_Data.Frame.GPUSceneExtractionActive)
            s_Data.SceneGPU.BeginStaticGroup(stableEntityId);
    }

    void Renderer3D::EndGPUSceneStaticGroup()
    {
        s_Data.SceneGPU.EndStaticGroup();
    }

    bool Renderer3D::RetainGPUSceneStaticGroup(u64 stableEntityId, std::span<const GPUSceneInstanceKey> keys,
                                               TArray<u32>& outLinks)
    {
        if (!s_Data.Frame.GPUSceneExtractionActive || s_Data.PathTracerEmissive.IsGathering() ||
            !s_Data.SceneGPU.RetainStaticGroup(stableEntityId))
        {
            return false;
        }
        for (const GPUSceneInstanceKey& key : keys)
        {
            outLinks.Add(static_cast<u32>(s_Data.Frame.GPUSceneDrawLinks.Num()));
            s_Data.Frame.GPUSceneDrawLinks.Add(GPUSceneDrawLink{ .m_InstanceKey = key });
        }
        s_Data.Frame.Stats.RetainedSceneRecords += static_cast<u32>(keys.size());
        return true;
    }

    const GPUSceneInstanceKey& Renderer3D::GetStagedGPUSceneInstanceKey(u32 link)
    {
        return s_Data.Frame.GPUSceneDrawLinks[link].m_InstanceKey;
    }

    void Renderer3D::ExtractGPUSceneFoliage(u64 owner, const glm::mat4& world, const Ref<StorageBuffer>& parent, bool newPublication)
    {
        if (!s_Data.Frame.GPUSceneExtractionActive && !s_Data.PhysicalFrame.LinkingDraws)
            return;

        // Transform-only parent. The zero geometry key cannot name a mesh.
        // Ray tracing has its own vegetation surfaces, never trace the parent.
        GPUSceneDrawLink request{};
        request.m_InstanceKey.m_EntityId = owner;
        if (s_Data.Frame.GPUSceneExtractionActive)
        {
            GPUSceneInstanceInput input{};
            input.m_WorldTransform = world;
            input.m_VisibilityMask = 0u;
            input.m_Flags = GPUSceneInstanceFlagTransformOnly;
            s_Data.SceneGPU.ExtractInstance(request.m_InstanceKey, input);
        }
        const auto link = static_cast<u32>(s_Data.Frame.GPUSceneDrawLinks.Num());
        s_Data.Frame.GPUSceneDrawLinks.Add(request);
        s_Data.Frame.FoliageParents.Add(FoliageParentUpload{ link, parent, newPublication });
    }

    std::span<const InstanceData> Renderer3D::CommitCrowdRaster(u64 owner, std::span<const InstanceData> placements,
                                                                sizet inlineCount, i32 pickingID, bool reset)
    {
        if (!s_Data.Frame.GPUSceneExtractionActive && !s_Data.PhysicalFrame.LinkingDraws)
            return {};
        return s_Data.SceneGPU.CommitCrowdRaster(owner, GetPhysicalFrameSerial(), placements, inlineCount,
                                                 InstancedMeshComponent::AssetStableIDNamespace, pickingID, reset);
    }

    u32 Renderer3D::LinkCrowdRaster(u32 surface, u64 owner, const InstanceData& member)
    {
        if (!s_Data.Frame.GPUSceneExtractionActive && !s_Data.PhysicalFrame.LinkingDraws)
            return GPUSceneDrawLinkNone;
        auto& links = s_Data.Frame.GPUSceneDrawLinks;
        if (surface == GPUSceneDrawLinkNone)
        {
            surface = static_cast<u32>(links.Num());
            links.Add(GPUSceneDrawLink{});
        }
        auto& link = links[surface];
        link.m_InstanceKey.m_EntityId = owner;
        link.m_InstanceKey.m_InstanceId = member.StableID;
        link.m_CrowdRow = member.GPUSceneRef.x;
        return surface;
    }

    void Renderer3D::ResolveGPUSceneDrawLinks()
    {
        OLO_PROFILE_FUNCTION();

        s_Data.Frame.GPUSceneLinkedDraws = 0;
        s_Data.Frame.GPUSceneUnlinkedDraws = 0;
        for (GPUSceneDrawLink& link : s_Data.Frame.GPUSceneDrawLinks)
        {
            link.m_Resolved = false;
            if (link.m_CrowdRow)
            {
                const auto* member = s_Data.SceneGPU.FindCrowdRaster(link.m_InstanceKey.m_EntityId,
                                                                     link.m_InstanceKey.m_InstanceId, link.m_CrowdRow);
                if (!member)
                {
                    ++s_Data.Frame.GPUSceneUnlinkedDraws;
                    continue;
                }
                link.ResolveCrowdRaster(link.m_InstanceKey.m_EntityId, *member, s_Data.View.RenderOrigin);
            }
            const GPUSceneHandle instance = s_Data.SceneGPU.FindInstance(link.m_InstanceKey);
            const GPUSceneInstance* record = s_Data.SceneGPU.GetInstanceRecord(instance);
            if (!record)
            {
                if (link.m_CrowdRow)
                {
                    // A missing deformed surface only denies the material
                    // reference. The raster row is already committed.
                    ++s_Data.Frame.GPUSceneLinkedDraws;
                    continue;
                }
                // Staged but not committed, or retired in the same frame. The
                // draw keeps the data it assembled itself; it is counted so a
                // path that stops consuming records is visible in the profiler
                // rather than merely still correct.
                ++s_Data.Frame.GPUSceneUnlinkedDraws;
                continue;
            }

            link.m_Resolved = true;
            link.m_Instance = instance;
            // The instance carries the material slot AND the generation that
            // slot had at commit. Both travel to the shader so a consumer can
            // reject a slot whose record was replaced under it.
            link.m_Material = GPUSceneHandle{ .m_Index = record->MaterialIndex,
                                              .m_Generation = record->MaterialGeneration };
            if (!link.m_CrowdRow)
            {
                link.m_CurrentTransform = DecodeGPUSceneTransform(record->CurrentTransform);
                link.m_PreviousTransform = DecodeGPUSceneTransform(record->PreviousTransform);
            }
            // Issue #1228: the deformation verdict travels with the record, so
            // a raster consumer and a debug view read one answer instead of
            // each re-deriving it from the skeleton they happen to hold.
            link.m_Animated = (record->Flags & GPUSceneInstanceFlagAnimated) != 0u;
            link.m_DeformationRevision = record->DeformationRevision;
            link.m_PreviousDeformationRevision = record->PreviousDeformationRevision;
            link.m_DeformationResetCause = record->DeformationResetCause;
            ++s_Data.Frame.GPUSceneLinkedDraws;
        }
        for (auto& upload : s_Data.Frame.FoliageParents)
        {
            const auto& link = s_Data.Frame.GPUSceneDrawLinks[upload.Link];
            if (!link.m_Resolved)
                continue;
            const GPUScenePlantParent parent{
                link.m_CurrentTransform, link.m_PreviousTransform, glm::transpose(glm::inverse(link.m_CurrentTransform)), { link.m_Instance.m_Index, link.m_Instance.m_Generation, upload.NewPublication ? 1u : 0u, 0u }
            };
            upload.Buffer->SetData(&parent, sizeof(parent));
        }
        s_Data.Frame.FoliageParents.Reset();
        s_Data.Frame.GPUSceneDrawLinksResolved = true;
    }

    const GPUSceneDrawLink* Renderer3D::GetGPUSceneDrawLink(u32 link)
    {
        if (!s_Data.Frame.GPUSceneDrawLinksResolved || link >= static_cast<sizet>(s_Data.Frame.GPUSceneDrawLinks.Num()))
        {
            return nullptr;
        }
        return &s_Data.Frame.GPUSceneDrawLinks[link];
    }

    bool Renderer3D::BindGPUSceneMaterials()
    {
        return s_Data.SceneGPU.HasGPUResources() && s_Data.SceneGPU.BindMaterials();
    }

    const MaterialShaderHeapTable& Renderer3D::GetMaterialShaderHeapTable()
    {
        return s_Data.RasterMaterialTextures;
    }

    u32 Renderer3D::GetGPUSceneLinkedDrawCount()
    {
        return s_Data.Frame.GPUSceneLinkedDraws;
    }

    u32 Renderer3D::GetGPUSceneUnlinkedDrawCount()
    {
        return s_Data.Frame.GPUSceneUnlinkedDraws;
    }

    bool Renderer3D::ExtractGPUSceneVirtualProxy(u64 stableEntityId, u32 partIndex,
                                                 const Ref<VertexBuffer>& vertexBuffer,
                                                 const Ref<IndexBuffer>& indexBuffer, u32 indexCount,
                                                 u32 vertexCount, const glm::mat4& worldTransform,
                                                 const GPUSceneMaterialKey& materialKey, bool castsShadow)
    {
        if (!s_Data.Frame.GPUSceneExtractionActive)
        {
            // Same rule as ExtractGPUSceneMesh: nobody is extracting, so there
            // is nothing to count. Every rejection BELOW this line is counted.
            return false;
        }

        if (!vertexBuffer || !indexBuffer || indexCount < 3u || (indexCount % 3u) != 0u || vertexCount == 0u)
        {
            s_Data.SceneGPU.ReportUnsupported(GPUSceneUnsupportedCategory::Virtualized);
            return false;
        }
        const RHI::ResourceHandle vertexHandle = vertexBuffer->GetRHIHandle();
        const RHI::ResourceHandle indexHandle = indexBuffer->GetRHIHandle();
        if (!vertexHandle.IsValid() || !indexHandle.IsValid())
        {
            s_Data.SceneGPU.ReportUnsupported(GPUSceneUnsupportedCategory::Virtualized);
            return false;
        }

        // The proxy covers the WHOLE buffer pair - one part, one dedicated
        // vertex/index buffer - so the range is (0, indexCount) and the key's
        // third component carries the part index instead of a submesh index.
        // It only has to make the key unique, and the buffer hashes already
        // do; carrying the part keeps the record readable in a dump.
        //
        // The instance key it returns is deliberately dropped, and cast away
        // rather than un-[[nodiscard]]ing the helper: a proxy never gets a
        // draw link (see the header) and the key is the only thing a link
        // would need, while the classic path DOES need the warning that
        // catches a forgotten one.
        static_cast<void>(StageGeometryAndInstance(
            s_Data.SceneGPU, stableEntityId, /*stableInstanceId*/ 0u,
            StagedGeometry{
                .m_VertexHandle = vertexHandle,
                .m_IndexHandle = indexHandle,
                .m_VertexAddress = vertexBuffer->GetDeviceAddress(),
                .m_IndexAddress = indexBuffer->GetDeviceAddress(),
                .m_SubRange = partIndex,
                .m_FirstIndex = 0u,
                .m_IndexCount = indexCount,
                .m_BaseVertex = 0,
                .m_VertexCount = vertexCount,
            },
            worldTransform, materialKey,
            castsShadow ? GPUSceneInstanceInput{}.m_VisibilityMask
                        : RayTracing::kVisibilityMaskNoShadowCast,
            // A ray-tracing proxy is the coarsest DAG cut: a rigid snapshot with
            // no palette. A SKINNED virtual part is refused a proxy upstream
            // (Renderer3DMeshSubmission.cpp), so this is never an animated
            // surface pretending to be rigid — it is a rigid one (issue #1228).
            GPUSceneAnimatedSurface{}));
        // No PathTracerEmissive::QueueSubmesh, and that is a real limitation
        // rather than an oversight: the emissive table walks a MeshSource
        // submesh's triangles, and the emitters it gathers must be the SAME
        // geometry the TLAS was built from or a next-event-estimation ray aims
        // at a surface that is not there. An emissive virtual mesh is
        // therefore hit by rays and shades correctly, but is not sampled as an
        // area light. SubmitVirtualMesh warns once when it sees one.
        return true;
    }

    void Renderer3D::ExtractGPUSceneLight(const GPUSceneLightKey& key, const GPUSceneLightInput& input)
    {
        if (!s_Data.Frame.GPUSceneExtractionActive)
        {
            return;
        }
        s_Data.SceneGPU.ExtractLight(key, input);
    }

    void Renderer3D::ExtractGPUSceneEnvironment()
    {
        if (!s_Data.Frame.GPUSceneExtractionActive)
        {
            return;
        }

        // The cubemap descriptors keep the object's own sampler state (the
        // default SamplerDesc{}), exactly as the per-draw material UBO mints
        // them; the BRDF LUT is a 2D texture and takes the material sampler.
        const bool heapEnabled = RHI::DescriptorHeap::Get().IsEnabled();
        const RHI::SamplerDesc cubeSampler{};
        GPUSceneEnvironmentInput input;
        input.m_Environment = ResolveRecordTexture(s_Data.Scene.GlobalEnvironmentMapID, heapEnabled, cubeSampler,
                                                   RHI::NullSamplerKind::Cube);
        input.m_Irradiance = ResolveRecordTexture(s_Data.Scene.GlobalIrradianceMapID, heapEnabled, cubeSampler,
                                                  RHI::NullSamplerKind::Cube);
        input.m_Prefilter = ResolveRecordTexture(s_Data.Scene.GlobalPrefilterMapID, heapEnabled, cubeSampler,
                                                 RHI::NullSamplerKind::Cube);
        input.m_BRDFLut = ResolveRecordTexture(s_Data.Scene.GlobalBRDFLutMapID, heapEnabled,
                                               HeapBinding::MaterialTexture2DSampler(), RHI::NullSamplerKind::Texture2D);
        input.m_Intensity = s_Data.Scene.GlobalIBLIntensity;

        // No published environment means no record: the slot is removed (and
        // retired) rather than carrying an all-invalid entry.
        const bool published = input.m_Environment.m_Handle.IsValid() || input.m_Irradiance.m_Handle.IsValid() ||
                               input.m_Prefilter.m_Handle.IsValid() || input.m_BRDFLut.m_Handle.IsValid();
        if (published)
        {
            s_Data.SceneGPU.ExtractEnvironment(GPUSceneEnvironmentKey{ .m_Owner = 0 }, input);
        }
    }

    void Renderer3D::ReportUnsupportedGPUScene(GPUSceneUnsupportedCategory category, u32 count)
    {
        if (s_Data.Frame.GPUSceneExtractionActive && count > 0)
        {
            s_Data.SceneGPU.ReportUnsupported(category, count);
        }
    }

    void Renderer3D::ReportAnimatedCensusGPUScene(const GPUSceneAnimatedStats& census)
    {
        if (s_Data.Frame.GPUSceneExtractionActive)
        {
            s_Data.SceneGPU.ReportAnimatedCensus(census);
        }
    }

    void Renderer3D::ReportFoliageCensusGPUScene(const GPUSceneFoliageStats& census)
    {
        if (s_Data.Frame.GPUSceneExtractionActive)
        {
            s_Data.SceneGPU.ReportFoliageCensus(census);
        }
    }

    void Renderer3D::ResetGPUScene()
    {
        InvalidateTemporalHistories(TemporalHistoryInvalidationCause::SceneReset);
        // PT suffix pools live outside the texture-history registry. Retired
        // scene slots must not become valid again merely by reusing their IDs.
        // In every view: the scene whose slots were retired is the one each of
        // them draws.
        ForEachViewResident([](RendererViewResident& view)
                            {
                                if (view.Pipeline)
                                    ++view.Pipeline->ReSTIRPTSceneEpoch; });
        // Their contents, not their shaders: the scene reset runs this at every
        // world change (#2108), a test fixture's set-up and teardown included.
        s_Data.VegetationSurfaces.ReleaseWorld();
        // The groom proxies go the same way and for the same reason: their
        // buffers ARE what the coats' BLASes were built over, so a reset that
        // dropped the GPU Scene records and left these resident would leave
        // acceleration structures naming storage nothing refills.
        s_Data.GroomSurfaces.ReleaseWorld();
        s_Data.DeformedSurfaces.ReleaseWorld();
        // The structures built over all of those buffers, now and not at the
        // next Update, because no frame need follow (#2130). It publishes no
        // TLAS address until an Update records one.
        s_Data.SceneRT.ReleaseWorld();
        s_Data.SceneRT.SetVegetationReady(false);
        s_Data.SceneRT.SetVegetationCastersReady(false);
        // The by-address tables filled from the records' materials and from
        // the world's emissive triangles. An empty world never rewrites the
        // emissive one, and no frame need follow to rewrite the others.
        s_Data.PathTracerEmissive.Shutdown();
        s_Data.PathTracerMaterialTextures.Shutdown();
        s_Data.RasterMaterialTextures.Shutdown();
        s_Data.Frame.FoliageParents.Reset();
        s_Data.SceneGPU.Reset();
        // Who traced the released world (#2167). Not RayTracingRequests: those
        // belong to the scopes that hold them.
        s_Data.RayTracingDemand = {};
        s_Data.Frame.GPUSceneExtractionActive = false;
        // A reload or backend switch tombstones every record, so every link
        // this frame produced now names a retired slot. Dropping the table is
        // what stops a resolved link from outliving its record: after this a
        // consumer sees "no link" until the next extraction rebuilds one.
        s_Data.Frame.PendingInstanceCulls.Reset();
        s_Data.Frame.GPUSceneDrawLinks.Reset();
        s_Data.Frame.GPUSceneDrawLinksResolved = false;
        s_Data.Frame.GPUSceneLinkedDraws = 0;
        s_Data.Frame.GPUSceneUnlinkedDraws = 0;
    }

    u32 Renderer3D::InvalidateTemporalHistories(
        TemporalHistoryInvalidationCause cause, std::optional<TemporalHistoryEffect> effect)
    {
        // An unscoped explicit reset includes the upscaler's private history,
        // which is not a TemporalHistoryRegistry plane. Do not restart clocks
        // or sampling sequences merely because visible content was replaced.
        if (cause == TemporalHistoryInvalidationCause::Manual && !effect && s_Data.Pipeline)
            if (auto fsr2 = s_Data.Pipeline->PostProcessPasses.FSR2)
                fsr2->RequestHistoryReset();

        // Whose histories a cause reaches (ADR 0026). What happened to the
        // WORLD (it was replaced, a record in it changed, the sampling
        // sequences every view shares restarted, the device changed) happened
        // to every view that draws it. Everything else is about one camera or
        // one view's configuration and reaches the active view only.
        const bool everyView = cause == TemporalHistoryInvalidationCause::SceneReset ||
                               cause == TemporalHistoryInvalidationCause::SceneMutated ||
                               cause == TemporalHistoryInvalidationCause::SamplingSequenceReset ||
                               cause == TemporalHistoryInvalidationCause::BackendChanged;
        if (!everyView)
            return s_Data.RGraph ? s_Data.RGraph->InvalidateTemporalHistories(cause, effect) : 0u;

        u32 invalidated = 0;
        ForEachViewResident([&invalidated, cause, effect](RendererViewResident& view)
                            {
                                if (view.RGraph)
                                    invalidated += view.RGraph->InvalidateTemporalHistories(cause, effect); });
        return invalidated;
    }

    u32 Renderer3D::InvalidateWorldTemporalHistories(std::optional<TemporalHistoryEffect> effect)
    {
        u32 invalidated = 0;
        ForEachViewResident([&invalidated, effect](RendererViewResident& view)
                            {
                                // The upscaler's private history, as the
                                // unscoped Manual reset above drops it.
                                if (!effect && view.Pipeline)
                                    if (auto fsr2 = view.Pipeline->PostProcessPasses.FSR2)
                                        fsr2->RequestHistoryReset();
                                if (view.RGraph)
                                    invalidated += view.RGraph->InvalidateTemporalHistories(
                                        TemporalHistoryInvalidationCause::Manual, effect); });
        return invalidated;
    }

    static_assert(Renderer3D::kSequenceSeedStride == kFrameSequenceSeedStride);

    void Renderer3D::ResetFrameSequences(u32 sequenceSeed)
    {
        // Seed 16 would start where seed 0 does: past it the runs repeat.
        OLO_CORE_ASSERT(sequenceSeed < kMaxFrameSequenceSeeds,
                        "ResetFrameSequences: seed {} has no index range of its own (seeds are 0..{})", sequenceSeed,
                        kMaxFrameSequenceSeeds - 1u);
        s_Data.Clock.FrameSequenceSeed = sequenceSeed;
        // The same 2^20 wrap the per-frame advance applies.
        s_Data.Clock.StochasticFrameIndex = (sequenceSeed * kSequenceSeedStride) & 0xFFFFFu;
        // The jitter repeats every eight phases, so the second lap of seeds
        // shifts the whole pattern on the torus: seed k and k+8 start at the
        // same phase and still sample different sub-pixel positions.
        {
            constexpr u32 kTAAJitterPhases = 8u; // RenderPipeline's kHaltonSequenceLength
            const u32 lap = sequenceSeed / kTAAJitterPhases;
            const auto radicalInverse = [](u32 index, u32 base)
            {
                f32 result = 0.0f;
                f32 fraction = 1.0f / static_cast<f32>(base);
                for (; index > 0u; index /= base, fraction /= static_cast<f32>(base))
                    result += static_cast<f32>(index % base) * fraction;
                return result;
            };
            s_Data.Clock.TAAJitterRotation = glm::vec2(radicalInverse(lap, 5u), radicalInverse(lap, 7u));
        }
        // The renderer's clocks restart as Init starts them: accumulators at
        // zero, baselines at the current (mockable) time so the first dt is 0.
        s_Data.Clock.CloudWindOffset = glm::vec2(0.0f);
        s_Data.Clock.CloudTime = 0.0f;
        s_Data.Clock.CloudPrevTimeSeconds = Time::GetTime();
        s_Data.Clock.FogTime = 0.0f;
        s_Data.Clock.FogPrevTimeSeconds = Time::GetTime();
        s_Data.Clock.MountainShadePrevTimeSeconds = Time::GetTime();
        s_Data.Clock.WindPrevTimeSeconds = Time::GetTime();
        if (WindSystem::IsInitialized())
            WindSystem::ResetClock();
        // Velocity on the next frame is measured against that frame itself,
        // not against the pose a different pre-roll left behind.
        s_Data.Scene.PoseHistoryResetPending = true;
        // Every view's own sequences, with that view active: a pass's
        // ResetFrameSequence may read the renderer through its accessors.
        ForEachView([sequenceSeed]()
                    { ResetActiveViewSequences(sequenceSeed); });
        // Every history of every view, not only those that declare the jitter:
        // a ReSTIR reservoir or a path-traced sum is as much a product of the
        // old sequence as TAA's colour is.
        InvalidateTemporalHistories(TemporalHistoryInvalidationCause::SamplingSequenceReset);
    }

    void Renderer3D::ResetActiveViewSequences(u32 sequenceSeed)
    {
        s_Data.ViewClock.TAAJitterFrameIndex = sequenceSeed;
        s_Data.ViewClock.TemporalUpscalePhaseIndex = 0;
        s_Data.View.CurrJitterUV = glm::vec2(0.0f);
        s_Data.View.PrevJitterUV = glm::vec2(0.0f);
        // These two wrap at 1024: sixteen seeds get sixteen phases.
        s_Data.ViewClock.CloudFrameIndex = (sequenceSeed * 64u) & 0x3FFu;
        s_Data.ViewClock.FogFrameIndex = (sequenceSeed * 64u) & 0x3FFu;
        s_Data.ViewClock.AutoExposurePrevTimeSeconds = Time::GetTime();
        // Camera velocity on the view's next frame is measured against that
        // frame itself.
        s_Data.View.MotionHistoryResetPending = true;
        if (s_Data.Pipeline)
        {
            s_Data.Pipeline->ForEachPass(
                [sequenceSeed](const auto& pass)
                {
                    // ForEachPass hands out const Refs; the passes themselves
                    // are the pipeline's to mutate, so reset through a copy.
                    if (auto mutablePass = pass)
                        mutablePass->ResetFrameSequence(sequenceSeed);
                });
        }
    }

    u64 Renderer3D::FrameSamplingContext::Fingerprint() const
    {
        u64 hash = 0xcbf29ce484222325ull;
        const auto mix = [&hash](u64 value)
        {
            hash ^= value + 0x9e3779b97f4a7c15ull + (hash << 6u) + (hash >> 2u);
        };
        const auto bits = [](f32 value)
        { return static_cast<u64>(std::bit_cast<u32>(value)); };
        mix(SequenceSeed);
        mix(StochasticFrameIndex);
        mix(TAAJitterFrameIndex);
        mix(TemporalUpscalePhaseIndex);
        mix(CloudFrameIndex);
        mix(FogFrameIndex);
        mix(bits(CurrJitterUV.x));
        mix(bits(CurrJitterUV.y));
        mix(bits(PrevJitterUV.x));
        mix(bits(PrevJitterUV.y));
        mix(bits(TAAJitterRotation.x));
        mix(bits(TAAJitterRotation.y));
        mix(bits(CloudWindOffset.x));
        mix(bits(CloudWindOffset.y));
        mix(bits(CloudTime));
        mix(bits(FogTime));
        mix(bits(WindTime));
        mix(static_cast<u64>(MotionHistoryResetPending));
        mix(PassSequenceState);
        mix(HistoryLineage);
        mix(static_cast<u64>(MockTimeActive));
        mix(MockTimeActive ? bits(MockTime) : 0u);
        return hash;
    }

    Renderer3D::FrameSamplingContext Renderer3D::GetFrameSamplingContext()
    {
        FrameSamplingContext context;
        context.SequenceSeed = s_Data.Clock.FrameSequenceSeed;
        context.StochasticFrameIndex = s_Data.Clock.StochasticFrameIndex;
        context.TAAJitterFrameIndex = s_Data.ViewClock.TAAJitterFrameIndex;
        context.TemporalUpscalePhaseIndex = s_Data.ViewClock.TemporalUpscalePhaseIndex;
        context.CloudFrameIndex = s_Data.ViewClock.CloudFrameIndex;
        context.FogFrameIndex = s_Data.ViewClock.FogFrameIndex;
        context.CurrJitterUV = s_Data.View.CurrJitterUV;
        context.PrevJitterUV = s_Data.View.PrevJitterUV;
        context.TAAJitterRotation = s_Data.Clock.TAAJitterRotation;
        context.CloudWindOffset = s_Data.Clock.CloudWindOffset;
        context.CloudTime = s_Data.Clock.CloudTime;
        context.FogTime = s_Data.Clock.FogTime;
        context.WindTime = WindSystem::IsInitialized() ? WindSystem::GetAccumulatedTime() : 0.0f;
        context.MotionHistoryResetPending = s_Data.View.MotionHistoryResetPending;
        u64 passState = 0;
        if (s_Data.Pipeline)
        {
            s_Data.Pipeline->ForEachPass(
                [&passState](const auto& pass)
                {
                    const u64 state = pass ? pass->GetFrameSequenceState() : 0u;
                    passState = passState * 0x100000001b3ull ^ state;
                });
        }
        context.PassSequenceState = passState;
        u64 lineage = 0;
        if (s_Data.RGraph)
        {
            for (const TemporalHistorySnapshot& history : s_Data.RGraph->GetTemporalHistoryRegistry().Snapshot())
            {
                // Only live lineages: an entry with no valid frame and no age
                // carries nothing into the next frame, and whether one exists
                // depends on which effects have EVER run in this process.
                if (!history.Valid && history.Age == 0u)
                    continue;
                const u64 key = (static_cast<u64>(history.Key.Effect) << 24u) |
                                (static_cast<u64>(history.Key.Resolution) << 16u) |
                                (static_cast<u64>(history.Key.Plane) << 8u);
                // Not the generation: it counts every invalidation the process
                // has seen, so two arms reset the same way would never match.
                const u64 state = (static_cast<u64>(history.Valid) << 32u) | history.Age;
                lineage = (lineage * 0x100000001b3ull) ^ (key + history.Key.View) ^ (state * 0x9e3779b97f4a7c15ull);
            }
        }
        context.HistoryLineage = lineage;
        context.MockTimeActive = Time::HasMockTime();
        context.MockTime = Time::GetMockTime();
        return context;
    }

    void Renderer3D::ResetFrameCamera()
    {
        // The whole view, by assignment (ADR 0025): a field added to
        // RendererViewState is reset here without being listed. The default
        // view has MotionHistoryResetPending set, so the next frame is its own
        // camera history, as on a fresh renderer.
        s_Data.View = {};
        // The view's texture histories were accumulated from the camera that
        // just went away. Forgetting the projection it was observed with (the
        // assignment above) would otherwise let them survive a reset that
        // lands on a different projection.
        InvalidateTemporalHistories(TemporalHistoryInvalidationCause::CameraCut);
    }

    void Renderer3D::ShiftOriginPoseHistory(u64 sceneOwnerToken, const glm::vec3& shift)
    {
        if (!Math::IsFinite(shift) || !(glm::dot(shift, shift) > 0.0f))
            return;
        if (sceneOwnerToken == 0 || !s_Data.SceneGPU.HasOwner(sceneOwnerToken))
            return;

        s_Data.SceneGPU.ShiftOrigin(shift);

        // Invalidate view-dependent pose sampling and LOD history. The
        // GPU Scene already shifted crowd placements with the rest of the
        // world, so their next velocity still includes real member motion.
        ++s_Data.PhysicalFrame.PoseHistoryResetGeneration;

        // The camera shifted by `+shift` with the world, so a point now at
        // `p + shift` was at `p` last frame: VP_prev_new = VP_prev_old * T(-shift).
        // When the culling camera is frozen (observer camera mode), its current
        // pose and frustum do not refresh from the render camera, so translate
        // them into the rebased frame as well while preserving orientation/cut.
        const glm::mat4 invShift = glm::translate(glm::mat4(1.0f), -shift);
        ForEachView([&shift, &invShift]()
                    {
                        if (s_Data.View.HasPreviousViewPosition)
                        {
                            s_Data.View.PreviousViewPos += shift;
                        }
                        if (!s_Data.View.MotionHistoryResetPending)
                        {
                            s_Data.View.PrevViewProjectionMatrix = s_Data.View.PrevViewProjectionMatrix * invShift;
                            if (!s_Data.View.CullingCameraFrozen)
                            {
                                s_Data.View.CullPrevViewProjectionMatrix = s_Data.View.CullPrevViewProjectionMatrix * invShift;
                            }
                        }
                        if (s_Data.View.CullingCameraFrozen)
                        {
                            s_Data.View.CullViewPos += shift;
                            s_Data.View.CullViewMatrix = s_Data.View.CullViewMatrix * invShift;
                            s_Data.View.CullViewProjectionMatrix = s_Data.View.CullViewProjectionMatrix * invShift;
                            s_Data.View.CullPrevViewProjectionMatrix = s_Data.View.CullPrevViewProjectionMatrix * invShift;
                            s_Data.View.ViewFrustum.Update(s_Data.View.CullViewProjectionMatrix);
                        } });
    }

    void Renderer3D::ResetSceneState()
    {
        // What the previous world left in the renderer (ADR 0025): object
        // pose history, environment identities, the scene's weather and water
        // publications and the sticky profile slots. The default scene state
        // has PoseHistoryResetPending set, so the first frame of the next world
        // measures object motion against itself rather than against whatever
        // entity happened to hold the same id before.
        //
        // The scene's render settings (fog, wind, snow, weather, skin) are in
        // that state too (#1689): a host publishes the incoming scene's after
        // this, and a scene that never publishes fog draws none.
        //
        // Not the view (a scene change is not a camera reset) and not the frame
        // clock (visible content being replaced does not restart sampling
        // sequences or time). The GPU Scene records go through ResetGPUScene
        // at the end, which an asset reload also calls without a scene change.
        //
        // RendererSceneState() and not {}: the struct is an aggregate, so {}
        // is aggregate initialisation and leaves the temporary's padding
        // unspecified, while () zero-initialises the whole object first. The
        // scene's settings publications in here are trivially copyable and are
        // copied padding and all. Nothing in the engine reads padding; the
        // cross-test state check did, and where the compiler gives it no way
        // to clear padding (RendererStateCheck::ComparesValueBitsOnly) it
        // still does. This keeps the reset from adding to that.
        s_Data.Scene = RendererSceneState();
        s_Data.SkinProfiles.Reset();
        s_Data.FoliageLeafProfiles.Reset();
        // The previous world's light clusters: a pass that captures them before the next
        // culling would otherwise walk that world's lists, or buffers bound on no device.
        if (s_Data.ForwardPlus)
            s_Data.ForwardPlus->DropWorldLights();
        // The caches passes built from the previous world's content (#1665):
        // the DDGI probe field, the VSM pages and the caster sets they diff
        // against. Each converges over many frames, so a kept one shows the
        // previous world's light and shadow for the first frames of the next.
        // Every view's, with that view active, as ResetFrameSequences does.
        ForEachView(
            []()
            {
                // Occlusion answers are about the previous world's walls.
                OcclusionStateManager::GetInstance().Clear();
                OcclusionQueryPool::GetInstance().ForgetResults();
                if (!s_Data.Pipeline)
                    return;
                s_Data.Pipeline->ForEachPass(
                    [](const auto& pass)
                    {
                        if (auto mutablePass = pass)
                            mutablePass->DropWorldCache();
                    });
            });
        // The snow depth field is the process-wide one of the same kind:
        // snowfall and footprints accumulated over the previous world's ground.
        SnowAccumulationSystem::Reset();
        // So are the shade between mountains and the heights it is made from (#2173).
        MountainShadeMap::Shutdown();
        // The decal diagnostic's target is an entity of the previous world,
        // and each view has its own.
        ForEachView([]()
                    { StopObservingDecalVisibility(); });
        // The last frame's groom submissions (#2108). They are recycled at the
        // next BeginScene, and each holds its groom asset, its binding and its
        // simulation buffers by Ref: a world followed by no frame (the end of a
        // test sweep, an editor stop with the viewport hidden) kept them all.
        // The root-transform pool is the same frame's arrays. The groom pass
        // only views the list, and its DropWorldCache above let go of the view.
        s_Data.Frame.GroomStrandRequests.Reset();
        s_Data.GroomRootTransformPool.Reset();
        // The GPU Scene records and the ray-traced vegetation and groom proxies
        // built over them (#2108), as an asset reload drops them, and the
        // temporal histories with them. The proxies are keyed by entity id
        // (the groom's also by asset handle, which a shipped asset keeps), and
        // entity ids restart in every world, so the next world's animal was
        // handed the previous world's ribbons, deformation and rest stream --
        // which held the previous world's groom asset by Ref -- until a frame
        // without that id retired them. They exist only where ray tracing does
        // (the Vulkan backend). Not the proxies alone: their buffers are what
        // the records' BLASes were built over.
        ResetGPUScene();
    }

    bool Renderer3D::HoldsWorldCache()
    {
        bool holds = MountainShadeMap::HoldsWorldCache();
        ForEachView(
            [&holds]()
            {
                if (!s_Data.Pipeline)
                    return;
                s_Data.Pipeline->ForEachPass(
                    [&holds](const auto& pass)
                    {
                        if (pass && pass->HoldsWorldCache())
                            holds = true;
                    });
            });
        return holds;
    }

    const GPUScene& Renderer3D::GetGPUScene()
    {
        return s_Data.SceneGPU;
    }

    RayTracing::RayTracingScene& Renderer3D::GetRayTracingScene()
    {
        return s_Data.SceneRT;
    }

    RayTracing::RayTracingProbe& Renderer3D::GetRayTracingProbe()
    {
        return s_Data.ProbeRT;
    }

    RayTracing::DeformedSurfaceCache& Renderer3D::GetDeformedSurfaceCache()
    {
        return s_Data.DeformedSurfaces;
    }

    const RayTracing::SceneStats& Renderer3D::GetRayTracingStats()
    {
        return s_Data.SceneRT.GetStats();
    }

    RayTracing::VegetationSurfaceCache& Renderer3D::GetVegetationSurfaceCache()
    {
        return s_Data.VegetationSurfaces;
    }

    const RayTracing::Demand& Renderer3D::GetRayTracingDemand()
    {
        return s_Data.RayTracingDemand;
    }

    Renderer3D::ScopedRayTracingRequest::ScopedRayTracingRequest()
    {
        ++s_Data.RayTracingRequests;
    }

    Renderer3D::ScopedRayTracingRequest::~ScopedRayTracingRequest()
    {
        --s_Data.RayTracingRequests;
    }

    RayTracing::Demand Renderer3D::ResolveRayTracingDemand()
    {
        RayTracing::Demand demand;
        // Every view, not only this one (ADR 0026): the scene is extracted and
        // its structures are built once a frame, by the primary view, and a
        // later view of the frame traces what was built then.
        if (s_Data.SceneRT.IsAvailable())
        {
            u32 techniques = 0u;
            ForEachViewResident([&techniques](const RendererViewResident& view)
                                { techniques |= RealizedMemoryTechniques(view); });
            // These two passes load no shader on a device whose shaders cannot
            // index the descriptor heap, so their settings trace nothing there.
            if (!HeapBinding::ShaderHeapIndexingSupported())
                techniques &= ~(MemoryTechniqueBit(MemoryTechnique::RayTracedShadows) |
                                MemoryTechniqueBit(MemoryTechnique::RayTracedReflections));
            demand = RayTracing::DemandFromTechniques(techniques);
            if (s_Data.ProbeRT.HasPendingBatch())
                demand.Add(RayTracing::Consumer::Probe);
        }
        if (s_Data.RayTracingRequests != 0u)
            demand.Add(RayTracing::Consumer::Explicit);
        return demand;
    }

    bool Renderer3D::WantsRayTracingRecords()
    {
        return s_Data.Frame.GPUSceneExtractionActive && s_Data.RayTracingDemand.Any();
    }

    bool Renderer3D::WantsRayTracingVegetation()
    {
        // Gated on the lights' requests alone, a scene whose lights ask for
        // ray-traced shadows built vegetation and groom proxies on a
        // raster-shadowed Deferred frame that no ray read: 24-58 ms of CPU in the
        // #1259 acceptance scene.
        return s_Data.Frame.GPUSceneExtractionActive && s_Data.RayTracingDemand.WantsVegetationAndCoats();
    }

    RayTracing::GroomSurfaceCache& Renderer3D::GetGroomSurfaceCache()
    {
        return s_Data.GroomSurfaces;
    }

    bool Renderer3D::WantsRayTracingGrooms()
    {
        // Deliberately the SAME predicate as WantsRayTracingVegetation rather
        // than a copy that could drift: both producers exist to feed the two
        // hybrid consumers, both consumers are Deferred-only, and a groom that
        // entered the TLAS on a path with no consumer would be conversion work
        // and acceleration-structure memory that no ray ever reads.
        return WantsRayTracingVegetation();
    }

    const GPUSceneFrameStats& Renderer3D::GetGPUSceneStats()
    {
        return s_Data.SceneGPU.GetLastFrameUpdate().m_Stats;
    }
} // namespace OloEngine
