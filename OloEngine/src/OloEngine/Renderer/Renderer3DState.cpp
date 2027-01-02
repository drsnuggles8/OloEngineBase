#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Renderer3DInternal.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/Occlusion/OcclusionCuller.h"
#include "OloEngine/Renderer/Occlusion/OcclusionQueryPool.h"
#include "OloEngine/Renderer/Occlusion/OcclusionState.h"
#include "OloEngine/Renderer/PipelineContentNotes.h"
#include "OloEngine/Terrain/Foliage/FoliageRenderer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"

#include <glm/gtc/matrix_transform.hpp>

namespace OloEngine
{
    namespace
    {
        bool s_ForceDisableCulling = false;
    } // namespace

    bool Renderer3D::IsShadowPassAvailable()
    {
        return s_Data.Pipeline->FrameCorePasses.Shadow != nullptr;
    }

    void Renderer3D::AddMeshShadowCaster(RHI::ResourceHandle vaoID, u32 indexCount, u32 baseIndex, const glm::mat4& transform,
                                         RHI::ResourceHandle shadowVaoID, const BoundingBox& worldBounds, bool twoSided,
                                         u8 cascadeMask, bool deforming, u32 drawLink, bool cascadesOnly)
    {
        if (auto shadowPass = s_Data.Pipeline->FrameCorePasses.Shadow; shadowPass)
        {
            shadowPass->AddMeshCaster(vaoID, indexCount, baseIndex, transform, shadowVaoID, worldBounds, twoSided, cascadeMask,
                                      deforming, drawLink, cascadesOnly);
        }
    }

    void Renderer3D::AddSkinnedShadowCaster(RHI::ResourceHandle vaoID, u32 indexCount, u32 baseIndex, const glm::mat4& transform,
                                            u32 boneBufferOffset, u32 boneCount, const BoundingBox& worldBounds,
                                            u8 cascadeMask, u32 drawLink)
    {
        if (auto shadowPass = s_Data.Pipeline->FrameCorePasses.Shadow; shadowPass)
        {
            shadowPass->AddSkinnedCaster(vaoID, indexCount, baseIndex, transform, boneBufferOffset, boneCount, worldBounds, cascadeMask, drawLink);
        }
    }

    void Renderer3D::AddCrowdShadowCaster(const Ref<CrowdShadowCaster>& caster, const BoundingBox& worldBounds, u64 key,
                                          u8 cascadeMask)
    {
        if (auto shadowPass = s_Data.Pipeline->FrameCorePasses.Shadow; shadowPass)
        {
            shadowPass->AddCrowdCaster(caster, worldBounds, key, cascadeMask);
        }
    }

    u32 Renderer3D::GetCrowdShadowCasterCountLastFrame()
    {
        const auto shadowPass = s_Data.Pipeline ? s_Data.Pipeline->FrameCorePasses.Shadow : nullptr;
        return shadowPass ? shadowPass->GetCrowdCasterCountLastFrame() : 0u;
    }

    void Renderer3D::AddTerrainShadowCaster(RHI::ResourceHandle vaoID, u32 indexCount, u32 patchVertexCount,
                                            const glm::mat4& transform, RHI::ResourceHandle heightmapTextureID,
                                            const ShaderBindingLayout::TerrainUBO& terrainUBO,
                                            const ShadowCasterFootprint& footprint,
                                            RHI::ResourceHandle splatmapTextureID, RHI::ResourceHandle splatmap1TextureID)
    {
        if (auto shadowPass = s_Data.Pipeline->FrameCorePasses.Shadow; shadowPass)
        {
            // The depth pass has no virtual-texture branch and no VT resources
            // bound, so the enable flag is cleared here rather than at each of
            // the three submit sites. Clearing it in ONE place is what keeps a
            // future depth-shader change from finding a stale "VT is on" in the
            // block it shares with the lit shaders (issue #715).
            ShaderBindingLayout::TerrainUBO depthUBO = terrainUBO;
            depthUBO.VTParams2 = glm::vec4(0.0f);
            shadowPass->AddTerrainCaster(vaoID, indexCount, patchVertexCount, transform, heightmapTextureID, depthUBO, footprint, splatmapTextureID, splatmap1TextureID);
        }
    }

    u32 Renderer3D::GetTerrainShadowCasterCountLastFrame()
    {
        const auto shadowPass = s_Data.Pipeline ? s_Data.Pipeline->FrameCorePasses.Shadow : nullptr;
        return shadowPass ? shadowPass->GetTerrainCasterCountLastFrame() : 0u;
    }

    CascadeShadowCache::Stats Renderer3D::GetCascadeCacheStats()
    {
        const auto shadowPass = s_Data.Pipeline ? s_Data.Pipeline->FrameCorePasses.Shadow : nullptr;
        return shadowPass ? shadowPass->GetCascadeCacheStats() : CascadeShadowCache::Stats{};
    }

    void Renderer3D::AddVoxelShadowCaster(RHI::ResourceHandle vaoID, u32 indexCount, const glm::mat4& transform,
                                          u32 instanceCount, const ShadowCasterFootprint& footprint)
    {
        if (auto shadowPass = s_Data.Pipeline->FrameCorePasses.Shadow; shadowPass)
        {
            shadowPass->AddVoxelCaster(vaoID, indexCount, transform, instanceCount, footprint);
        }
    }

    void Renderer3D::AddFoliageShadowCaster(FoliageRenderer* renderer, const Ref<Shader>& depthShader, f32 time)
    {
        if (auto shadowPass = s_Data.Pipeline->FrameCorePasses.Shadow; shadowPass)
        {
            // The pass declarations' content hook (#1669) for the one shadow
            // program content supplies: a foliage layer hands its own depth
            // shader with the caster, so the shadow pass cannot declare it by
            // name; it declares the lane, and this notes the shader.
            if (depthShader)
                PipelineContentNotes::Note(DrawContentLane::ShadowCaster, depthShader->GetRHIHandle());
            // ...and the renderer's own program for its impostor layers, which
            // it draws in place of the layer's shader (FoliageRenderer's shadow
            // draw). The shadow pass declares the virtual-shadow-map override.
            if (renderer != nullptr && renderer->GetImpostorDepthShader())
            {
                PipelineContentNotes::Note(DrawContentLane::ShadowCaster,
                                           renderer->GetImpostorDepthShader()->GetRHIHandle());
            }
            shadowPass->AddFoliageCaster(renderer, depthShader, time);
        }
    }

    void Renderer3D::SubmitDDGIVolume(const DDGIVolumeDesc& desc)
    {
        if (auto ddgiPass = s_Data.Pipeline->FrameCorePasses.DDGIProbeUpdate; ddgiPass)
        {
            ddgiPass->SubmitVolume(desc);
        }
    }

    bool Renderer3D::HasOffscreenShadowReceivers()
    {
        if (s_Data.Frame.PlanarReflectionEnabled)
            return true;
        const auto ddgiPass = s_Data.Pipeline ? s_Data.Pipeline->FrameCorePasses.DDGIProbeUpdate : nullptr;
        return ddgiPass && ddgiPass->HasVolume();
    }

    f32 Renderer3D::GetLightShaftReach()
    {
        const FogSettings& fog = s_Data.Scene.Fog;
        return fog.Enabled && fog.EnableVolumetric && fog.EnableLightShafts ? fog.GetFroxelReach() : 0.0f;
    }

    bool Renderer3D::IsDDGICollectingCasters()
    {
        if (s_Data.Frame.AuxCasterSink != nullptr)
        {
            return true;
        }
        // Sphere-proxy AO (issue #710) is the third consumer of this funnel.
        // Answering yes here is what makes Scene.cpp build the casters at all;
        // AddDDGICaster below keeps the bounds off them.
        if (s_Data.Frame.AOProxyCollecting)
        {
            return true;
        }
        auto ddgiPass = s_Data.Pipeline->FrameCorePasses.DDGIProbeUpdate;
        return ddgiPass && ddgiPass->WantsCasters();
    }

    void Renderer3D::AddDDGICaster(const DDGIMeshCaster& caster)
    {
        if (s_Data.Frame.AuxCasterSink != nullptr)
        {
            s_Data.Frame.AuxCasterSink->Add(caster);
        }
        // Sphere-proxy AO keeps only the world AABB (issue #710) — it fits
        // spheres to bounds, so the VAO, material and transform are dead weight.
        if (s_Data.Frame.AOProxyCollecting)
        {
            s_Data.Frame.AOProxyBounds.Add(caster.worldBounds);
        }
        // Only feed the DDGI pass when IT asked for casters this frame — the
        // aux sink alone must not push bake-time geometry into the pass's
        // per-frame list (it would double up with the frame's own traversal).
        if (auto ddgiPass = s_Data.Pipeline->FrameCorePasses.DDGIProbeUpdate;
            ddgiPass && ddgiPass->WantsCasters())
        {
            ddgiPass->AddMeshCaster(caster);
        }
    }

    void Renderer3D::SubmitAmbientOccluders(std::span<const AmbientOccluder> boxes)
    {
        auto& kept = s_Data.Frame.AmbientOccluders;
        kept.Reset();
        if (s_Data.Scene.Overcast > 0.0f)
            kept.Append(boxes.data(), static_cast<i32>(boxes.size()));
    }

    void Renderer3D::SetAuxCasterSink(TArray<DDGIMeshCaster>* sink)
    {
        s_Data.Frame.AuxCasterSink = sink;
    }

    DDGIProbeUpdatePass* Renderer3D::GetDDGIPass()
    {
        return s_Data.Pipeline ? s_Data.Pipeline->FrameCorePasses.DDGIProbeUpdate.Raw() : nullptr;
    }

    RayTracedShadowPass* Renderer3D::GetRayTracedShadowPass()
    {
        return s_Data.Pipeline ? s_Data.Pipeline->SceneCompositePasses.RayTracedShadow.Raw() : nullptr;
    }

    GroomRenderPass* Renderer3D::GetGroomRenderPass()
    {
        return s_Data.Pipeline ? s_Data.Pipeline->RenderStreamPasses.Groom.Raw() : nullptr;
    }

    u64 Renderer3D::SetGroomCacheBudgetBytes(u64 bytes)
    {
        GroomRenderPass* pass = s_Data.Pipeline ? s_Data.Pipeline->RenderStreamPasses.Groom.Raw() : nullptr;
        if (pass == nullptr)
        {
            return 0;
        }
        const u64 previous = pass->GetCacheBudgetBytes();
        pass->SetCacheBudgetBytes(bytes);
        return previous;
    }

    RayTracedReflectionPass* Renderer3D::GetRayTracedReflectionPass()
    {
        return s_Data.Pipeline ? s_Data.Pipeline->PostProcessPasses.RayTracedReflection.Raw() : nullptr;
    }

    std::optional<f32> Renderer3D::ReadAdaptedLuminance()
    {
        const auto toneMap = s_Data.Pipeline ? s_Data.Pipeline->PostProcessPasses.ToneMap : nullptr;
        return toneMap ? toneMap->ReadAdaptedLuminance() : std::nullopt;
    }

    GpuPathTracerPass* Renderer3D::GetGpuPathTracerPass()
    {
        return s_Data.Pipeline ? s_Data.Pipeline->PostProcessPasses.GpuPathTracer.Raw() : nullptr;
    }

    ReSTIRDIPass* Renderer3D::GetReSTIRDIPass()
    {
        return s_Data.Pipeline ? s_Data.Pipeline->SceneCompositePasses.ReSTIRDI.Raw() : nullptr;
    }

    ReSTIRPTPass* Renderer3D::GetReSTIRPTPass()
    {
        return s_Data.Pipeline ? s_Data.Pipeline->SceneCompositePasses.ReSTIRPT.Raw() : nullptr;
    }

    ReSTIRGIPass* Renderer3D::GetReSTIRGIPass()
    {
        return s_Data.Pipeline ? s_Data.Pipeline->SceneCompositePasses.ReSTIRGI.Raw() : nullptr;
    }

    void Renderer3D::SetViewPosition(const glm::vec3& position)
    {
        s_Data.View.ViewPos = position;
        // Keep the culling camera following unless it is frozen (issue #726).
        // Scene pushes the position here AFTER BeginScene, so the mirror in
        // RefreshCullingCamera() alone would leave the cull position one call
        // behind on the runtime-camera path.
        if (!s_Data.View.CullingCameraFrozen)
            s_Data.View.CullViewPos = position;
    }

    void Renderer3D::SetPrimaryDirectionalLightDirection(const glm::vec3& direction)
    {
        s_Data.Scene.PrimaryDirectionalLightDir = direction;
    }

    void Renderer3D::SetPrimaryDirectionalLightRadiance(const glm::vec3& radiance)
    {
        s_Data.Scene.PrimaryDirectionalLightRadiance = radiance;
    }

    void Renderer3D::SetRayTracedShadowLightRequests(std::span<const RayTracedShadowLightRequest> requests)
    {
        s_Data.Frame.RayTracedShadowLightRequests.Reset();
        s_Data.Frame.RayTracedShadowLightRequests.Append(requests.data(), static_cast<i64>(requests.size()));
        // Only while this frame's records are being written: a later view of the
        // frame publishes its lights again, and nothing new is extracted for it.
        if (s_Data.Frame.GPUSceneExtractionActive && !requests.empty())
            s_Data.RayTracingDemand.LightsRequestTracedShadows();
    }

    void Renderer3D::SetGroomStrandRequests(std::span<const GroomStrandRequest> requests)
    {
        s_Data.Frame.GroomStrandRequests.Reset();
        s_Data.Frame.GroomStrandRequests.Reserve(static_cast<i64>(requests.size()));
        for (const auto& request : requests)
            s_Data.Frame.GroomStrandRequests.Add(request);
        // A fading coat's outgoing copy VIEWS its primary's roots (#1612,
        // CrossFadeRootTransforms), and a copy of the list copied the view: it
        // still points at the SOURCE primary's block, which its owner may
        // recycle. Re-point it at the copied primary, which the producer always
        // places immediately before it.
        auto& copied = s_Data.Frame.GroomStrandRequests;
        for (i64 i = 1; i < copied.Num(); ++i)
        {
            if (copied[i].IsCrossFadeSecondary() && !copied[i].CrossFadeRootTransforms.empty())
            {
                OLO_CORE_ASSERT(copied[i].CrossFadeRootTransforms.data() == requests[static_cast<sizet>(i - 1)].DrawnRoots().data(),
                                "a cross-fade partner must follow the primary whose roots it views");
                copied[i].CrossFadeRootTransforms = copied[i - 1].DrawnRoots();
            }
        }
    }

    void Renderer3D::SetGroomStrandRequests(TArray64<GroomStrandRequest>&& requests) noexcept
    {
        // Move the storage without copying per-groom root/simulation buffers.
        s_Data.Frame.GroomStrandRequests = std::move(requests);
    }

    void Renderer3D::RecycleGroomStrandRequests() noexcept
    {
        // The frame just drawn is done with its requests; their root-transform
        // arrays go to the pool rather than back to the allocator (#1533 E1).
        // Whatever the last frame's producers did not take is dropped here, so
        // the pool is bounded by one frame's arrays.
        s_Data.GroomRootTransformPool.Empty();
        for (GroomStrandRequest& request : s_Data.Frame.GroomStrandRequests)
        {
            if (request.RootTransforms.Max() > 0)
            {
                s_Data.GroomRootTransformPool.Add(std::move(request.RootTransforms));
            }
        }
        s_Data.Frame.GroomStrandRequests.Empty();
    }

    void Renderer3D::TakePooledGroomRootTransforms(TArray<GroomRootTransform>& storage, u32 needed) noexcept
    {
        auto& pool = s_Data.GroomRootTransformPool;
        if (static_cast<u64>(storage.Max()) >= needed || pool.IsEmpty())
        {
            return;
        }
        // The smallest array that fits, so a herd's small coats do not take the
        // big one's; none fits, the biggest, which then grows once.
        i32 best = -1;
        for (i32 i = 0; i < pool.Num(); ++i)
        {
            const u64 capacity = static_cast<u64>(pool[i].Max());
            if (best < 0)
            {
                best = i;
                continue;
            }
            const u64 bestCapacity = static_cast<u64>(pool[best].Max());
            const bool fits = capacity >= needed;
            const bool bestFits = bestCapacity >= needed;
            if ((fits && (!bestFits || capacity < bestCapacity)) || (!fits && !bestFits && capacity > bestCapacity))
            {
                best = i;
            }
        }
        storage = std::move(pool[best]);
        pool.RemoveAtSwap(best);
    }

    void Renderer3D::SetCameraClipPlanes(f32 nearClip, f32 farClip)
    {
        s_Data.View.CameraNearClip = nearClip;
        s_Data.View.CameraFarClip = farClip;
        if (!s_Data.View.CullingCameraFrozen)
        {
            s_Data.View.CullNearClip = nearClip;
            s_Data.View.CullFarClip = farClip;
        }
    }

    void Renderer3D::UploadMultiLightUBO(const UBOStructures::MultiLightUBO& data, i32 activeLightCount)
    {
        OLO_PROFILE_FUNCTION();

        if (s_Data.MultiLightBuffer)
        {
            // Clamp to valid range to prevent buffer overrun
            activeLightCount = std::clamp(activeLightCount, 0, static_cast<i32>(UBOStructures::MultiLightUBO::MAX_LIGHTS));

            // Only upload header (16 bytes) + active lights to minimize CPU→GPU transfer
            constexpr u32 headerSize = 4 * sizeof(i32); // LightCount, MaxLights, ShadowCasterCount, DirectionalLightCount
            const u32 uploadSize = headerSize + static_cast<u32>(activeLightCount) * static_cast<u32>(sizeof(UBOStructures::MultiLightData));

            // Camera-relative (issue #429): light positions are world-space, but
            // the lit pass evaluates lightDir = lightPos - worldPos with a
            // render-relative worldPos, so shift the active lights' positions by
            // the render origin. Directional lights (Position.w == 0) do not use
            // Position, so shifting their xyz is harmless. Always route through a
            // temp copy (the shift and/or the count fixup both need one); at the
            // origin the subtraction is a no-op and the bytes are identical to
            // before. Point/spot Position.w (the type tag) is preserved.
            const glm::vec3 origin = s_Data.View.RenderOrigin;
            UBOStructures::MultiLightUBO temp = data;
            temp.LightCount = activeLightCount;
            for (i32 i = 0; i < activeLightCount; ++i)
            {
                temp.Lights[i].Position.x -= origin.x;
                temp.Lights[i].Position.y -= origin.y;
                temp.Lights[i].Position.z -= origin.z;
            }
            s_Data.MultiLightBuffer->SetData(&temp, uploadSize);
        }
    }

    void Renderer3D::UploadLightProbeData(const ShaderBindingLayout::LightProbeVolumeUBO& uboData,
                                          const void* shData, u32 shDataSize)
    {
        OLO_PROFILE_FUNCTION();

        if (s_Data.LightProbeVolumeUBO)
        {
            // Camera-relative (issue #429): the probe-grid lookup indexes by
            // (worldPos - BoundsMin)/spacing with a render-relative worldPos, so
            // shift the world-space AABB corners by the render origin. The grid
            // spacing/dimensions are unchanged, so every probe's implicit sample
            // position shifts consistently and the indexing is invariant. No-op
            // at the origin.
            ShaderBindingLayout::LightProbeVolumeUBO shifted = uboData;
            shifted.BoundsMin -= glm::vec4(s_Data.View.RenderOrigin, 0.0f);
            shifted.BoundsMax -= glm::vec4(s_Data.View.RenderOrigin, 0.0f);
            s_Data.LightProbeVolumeUBO->SetData(&shifted, ShaderBindingLayout::LightProbeVolumeUBO::GetSize());
        }

        if (shData && shDataSize > 0)
        {
            if (!s_Data.LightProbeSHBuffer || s_Data.LightProbeSHBuffer->GetSize() < shDataSize)
            {
                s_Data.LightProbeSHBuffer = StorageBuffer::Create(shDataSize, ShaderBindingLayout::SSBO_LIGHT_PROBES);
            }
            s_Data.LightProbeSHBuffer->SetData(shData, shDataSize);
        }
        // When no SH data is provided, the UBO's Enabled field should already be 0,
        // causing the shader to early-out. The SSBO remains bound from init (zeroed).
    }

    void Renderer3D::UploadLightmapData(const ShaderBindingLayout::LightmapUBO& uboData,
                                        const Ref<Texture2DArray>& atlas)
    {
        OLO_PROFILE_FUNCTION();

        // Dirty guard: the caller uploads every frame, the values change only
        // on resolve/toggle. All LightmapUBO bytes are named members (explicit
        // pad), so memcmp sees no indeterminate padding.
        if (s_Data.LightmapUBO &&
            (!s_Data.LightmapUBOUploaded || std::memcmp(&s_Data.LastLightmapUBO, &uboData, sizeof(uboData)) != 0))
        {
            s_Data.LightmapUBO->SetData(&uboData, ShaderBindingLayout::LightmapUBO::GetSize());
            s_Data.LastLightmapUBO = uboData;
            s_Data.LightmapUBOUploaded = true;
        }

        // Publish the atlas at TEX_LIGHTMAP for slot-based AND heap-bindless
        // readers alike (LightmapSampling.glsl is a shared include, so its
        // sampler stays slot-based and this call is what keeps both routes fed —
        // the same mechanism the DDGI atlases use). The white placeholder keeps
        // the sampler valid when no bake exists; uboData.Enabled == 0 gates any
        // actual sampling then. Deliberately NOT dirty-guarded: the publish is
        // a CPU table update + bind, and re-publishing every frame self-heals
        // across heap/topology resets (see render-pipeline-caches).
        // The placeholder is an ARRAY, not s_Data.WhiteTexture: TEX_LIGHTMAP's
        // sampler is a sampler2DArray since issue #868, and binding a
        // GL_TEXTURE_2D there is undefined rather than merely wrong-looking.
        const Ref<Texture2DArray>& bound = atlas ? atlas : s_Data.LightmapPlaceholderAtlas;
        if (bound)
        {
            // NullSamplerKind::Texture2DArray, not the Texture2D default: the
            // fallback descriptor minted for an invalid handle has to match the
            // shader's sampler2DArray, or a Vulkan bindless read of an
            // unpublished slot samples a 2D null view (issue #868).
            HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_LIGHTMAP, bound->GetRHIHandle(),
                                                     RHI::HeapSlotLifetime::Persistent, {},
                                                     RHI::NullSamplerKind::Texture2DArray);
        }
    }

    void Renderer3D::SetGlobalIBL(RHI::ResourceHandle irradianceMap, RHI::ResourceHandle prefilterMap,
                                  RHI::ResourceHandle brdfLutMap, RHI::ResourceHandle environmentMap,
                                  f32 iblIntensity)
    {
        s_Data.Scene.GlobalIrradianceMapID = irradianceMap;
        s_Data.Scene.GlobalPrefilterMapID = prefilterMap;
        s_Data.Scene.GlobalBRDFLutMapID = brdfLutMap;
        s_Data.Scene.GlobalEnvironmentMapID = environmentMap;
        s_Data.Scene.GlobalIBLIntensity = iblIntensity;
    }

    void Renderer3D::ClearGlobalIBL()
    {
        s_Data.Scene.GlobalIrradianceMapID = {};
        s_Data.Scene.GlobalPrefilterMapID = {};
        s_Data.Scene.GlobalBRDFLutMapID = {};
        s_Data.Scene.GlobalEnvironmentMapID = {};
        s_Data.Scene.GlobalIBLIntensity = 1.0f;
    }

    void Renderer3D::OverrideGlobalIrradiance(RHI::ResourceHandle irradianceMap, f32 iblIntensity)
    {
        s_Data.Scene.GlobalIrradianceMapID = irradianceMap;
        s_Data.Scene.GlobalIBLIntensity = iblIntensity;
    }

    void Renderer3D::UploadUnderwaterFogUBO(const UnderwaterFogUBOData& data)
    {
        OLO_PROFILE_FUNCTION();

        if (s_Data.UnderwaterFogBuffer)
        {
            // Camera-relative (issue #429): the underwater-fog / caustic pass
            // reconstructs a world position from the scene depth via its OWN
            // world-space InverseViewProjection. Because the depth was written by
            // the render-relative geometry (ndc = VP_rel * worldPos_rel),
            //   inverse(VP_world) * ndc == translate(O) * worldPos_rel == worldPos_ABSOLUTE,
            // so the reconstruction lands in absolute world space *for free* — the
            // caustic/god-ray patterns and the water-surface-height compare are
            // therefore correct with NO shift here (keep CameraPos / WaterSurfaceY
            // / InverseViewProjection in world space). Depth-based fog is a
            // difference, so it is invariant either way.
            s_Data.UnderwaterFogBuffer->SetData(&data, UnderwaterFogUBOData::GetSize());
        }
    }

    void Renderer3D::EnableFrustumCulling(bool enable)
    {
        s_Data.FrustumCullingEnabled = enable;
    }

    bool Renderer3D::IsFrustumCullingEnabled()
    {
        if (s_ForceDisableCulling)
            return false;
        return s_Data.FrustumCullingEnabled;
    }

    void Renderer3D::EnableDynamicCulling(bool enable)
    {
        s_Data.DynamicCullingEnabled = enable;
    }

    bool Renderer3D::IsDynamicCullingEnabled()
    {
        if (s_ForceDisableCulling)
            return false;
        return s_Data.DynamicCullingEnabled;
    }

    const Frustum& Renderer3D::GetViewFrustum()
    {
        return s_Data.View.ViewFrustum;
    }

    // ---- Observer camera / frozen culling camera (issue #726) --------------

    void Renderer3D::SetCullingCameraFrozen(bool frozen)
    {
        if (frozen == s_Data.View.CullingCameraFrozen)
            return;

        if (frozen)
        {
            // Snapshot the CURRENT render camera as the culling camera. Doing
            // it here rather than letting the next RefreshCullingCamera() skip
            // its copy means the freeze captures the frame the user was looking
            // at when they pressed the button, not whatever the observer has
            // already drifted to by the next BeginScene.
            s_Data.View.CullViewMatrix = s_Data.View.ViewMatrix;
            s_Data.View.CullProjectionMatrix = s_Data.View.ProjectionMatrix;
            s_Data.View.CullViewProjectionMatrix = s_Data.View.ViewProjectionMatrix;
            s_Data.View.CullViewPos = s_Data.View.ViewPos;
            s_Data.View.CullNearClip = s_Data.View.CameraNearClip;
            s_Data.View.CullFarClip = s_Data.View.CameraFarClip;
            // The retained Hi-Z pyramid stops being regenerated from this point
            // (GenerateOcclusionHZB early-outs while frozen), so the VP that
            // describes it has to be pinned to the same instant. Without this
            // the pyramid is the frozen camera's depth while the reprojection
            // matrix is the observer's, and the occlusion cull rejects a
            // plausible-but-wrong set — the exact failure mode this whole tool
            // exists to make impossible to miss.
            s_Data.View.CullPrevViewProjectionMatrix = s_Data.View.PrevViewProjectionMatrix;
        }

        s_Data.View.CullingCameraFrozen = frozen;
        // Keep the settings bool in step so the checkboxes that read it show the
        // truth after an MCP or code-driven toggle, and so the reconcile at the
        // top of RefreshCullingCamera() does not immediately undo this.
        s_Data.Settings.ObserverCameraEnabled = frozen;

        if (!frozen)
        {
            // Unfreezing: re-mirror immediately so a consumer that reads the
            // culling camera between here and the next BeginScene (an MCP query,
            // an editor panel) never sees the stale frozen values.
            RefreshCullingCamera();
            // The pyramid still holds the frozen camera's depth and
            // CullPrevViewProjectionMatrix still describes it, so the pair stays
            // consistent; EndScene's regeneration resumes this frame and the
            // next frame's cull is live again.
        }

        OLO_CORE_INFO("Renderer3D: culling camera {}", frozen ? "FROZEN (observer camera active)" : "unfrozen");
    }

    bool Renderer3D::IsCullingCameraFrozen()
    {
        return s_Data.View.CullingCameraFrozen;
    }

    const glm::mat4& Renderer3D::GetCullViewMatrix()
    {
        return s_Data.View.CullViewMatrix;
    }

    const LODViewParams& Renderer3D::GetLODViewParams()
    {
        return s_Data.View.LODView;
    }

    f32 Renderer3D::GetCullPixelScale()
    {
        const auto& view = s_Data.View;
        if (std::abs(view.CullProjectionMatrix[3][3] - 1.0f) < 1e-5f)
            return 0.0f;
        const f32 scale = 0.5f * static_cast<f32>(view.LODView.ScreenHeight) / view.LODView.TanHalfFovY;
        return std::isfinite(scale) ? scale : 0.0f;
    }

    const glm::mat4& Renderer3D::GetCullProjectionMatrix()
    {
        return s_Data.View.CullProjectionMatrix;
    }

    const glm::mat4& Renderer3D::GetCullViewProjectionMatrix()
    {
        return s_Data.View.CullViewProjectionMatrix;
    }

    const glm::vec3& Renderer3D::GetCullViewPosition()
    {
        return s_Data.View.CullViewPos;
    }

    f32 Renderer3D::GetCullNearClip()
    {
        return s_Data.View.CullNearClip;
    }

    f32 Renderer3D::GetCullFarClip()
    {
        return s_Data.View.CullFarClip;
    }

    const glm::mat4& Renderer3D::GetCullViewProjectionRelative()
    {
        return s_Data.View.CullViewProjectionRelative;
    }

    const glm::vec3& Renderer3D::GetCullViewPositionRelative()
    {
        return s_Data.View.CullViewPosRelative;
    }

    const glm::vec2& Renderer3D::GetCullProjParams()
    {
        return s_Data.View.CullProjParams;
    }

    void Renderer3D::SetForceDisableCulling(bool disable)
    {
        s_ForceDisableCulling = disable;
        if (disable)
        {
            EnableFrustumCulling(false);
            EnableDynamicCulling(false);
            OLO_CORE_WARN("Renderer3D: All culling forcibly disabled for debugging!");
        }
    }

    bool Renderer3D::IsForceDisableCulling()
    {
        return s_ForceDisableCulling;
    }

    void Renderer3D::EnableDepthPrepass(bool enable)
    {
        OLO_PROFILE_FUNCTION();
        s_Data.DepthPrepassEnabled = enable;
    }

    bool Renderer3D::IsDepthPrepassEnabled()
    {
        return s_Data.DepthPrepassEnabled;
    }

    void Renderer3D::EnableDepthAwareClusterCulling(bool enable)
    {
        s_Data.DepthAwareClusterCullingEnabled = enable;
    }

    bool Renderer3D::IsDepthAwareClusterCullingEnabled()
    {
        return s_Data.DepthAwareClusterCullingEnabled;
    }

    bool Renderer3D::ComputeSettingsDerivedDepthPrepass()
    {
        // Forward+ compute culling requires the depth pre-pass.
        // Include the Auto case: when Forward+ can dynamically activate,
        // the depth buffer must already be available for the culling dispatch.
        // Deferred likewise needs the depth buffer before the lighting pass —
        // the G-Buffer depth attachment is populated by the scene pass MRT
        // writes, and the depth-prepass additionally supports Forward+ tile
        // culling reused by DeferredLightingPass.
        const auto& settings = s_Data.Settings;
        return settings.DepthPrepassEnabled || (settings.Path == RenderingPath::ForwardPlus) || (settings.Path == RenderingPath::Deferred) || (settings.Path == RenderingPath::Forward && settings.ForwardPlusAutoSwitch);
    }

    void Renderer3D::EnableOcclusionCulling(bool enable)
    {
        OLO_PROFILE_FUNCTION();
        s_Data.OcclusionCullingEnabled = enable;
        if (enable)
        {
            auto& queryPool = OcclusionQueryPool::GetInstance();
            if (!queryPool.IsInitialized())
            {
                queryPool.Initialize(1024);
            }
            if (auto& culler = OcclusionCuller::GetInstance(); !culler.IsInitialized())
            {
                culler.Initialize();
            }
            OcclusionStateManager::GetInstance().SetMaxQueries(queryPool.GetMaxQueries());
        }
    }

    bool Renderer3D::IsOcclusionCullingEnabled()
    {
        return s_Data.OcclusionCullingEnabled;
    }

    void Renderer3D::EnableHZBOcclusionCulling(bool enable)
    {
        // GPU Hi-Z occlusion cull for instanced static geometry (#431). When
        // toggled off, the persistent pyramid is invalidated so a later
        // re-enable starts cleanly from this frame's depth rather than stale
        // data — and the GPU cull immediately falls back to frustum-only.
        s_Data.HZBOcclusionCullingEnabled = enable;
        if (!enable)
            s_Data.View.OcclusionHZBValid = false;
    }

    bool Renderer3D::IsHZBOcclusionCullingEnabled()
    {
        // Honour the global debug override, same as IsFrustumCullingEnabled() /
        // IsDynamicCullingEnabled() — "all culling forcibly disabled" must also
        // turn off the HZB occlusion path.
        if (s_ForceDisableCulling)
            return false;
        return s_Data.HZBOcclusionCullingEnabled;
    }

    void Renderer3D::SetHZBOcclusionDepthBias(f32 bias)
    {
        s_Data.HZBOcclusionDepthBias = bias;
    }

    Renderer3D::Statistics& Renderer3D::GetStats()
    {
        return s_Data.Frame.Stats;
    }

    void Renderer3D::ResetStats()
    {
        s_Data.Frame.Stats.Reset();
    }

    void Renderer3D::ApplyRendererSettings()
    {
        OLO_PROFILE_FUNCTION();
        auto& settings = s_Data.Settings;

        // Clamp MSAA sample count to what the driver advertises. The combo
        // box exposes 1/2/4/8 but older or mobile GPUs may cap at 4. Logs
        // on clamp so users notice rather than silently dropping samples.
        if (const u32 maxSamples = GetMaxMSAASamples(); maxSamples > 0)
        {
            const u32 requested = settings.Deferred.MSAASampleCount;
            if (requested > maxSamples)
            {
                OLO_CORE_WARN("Renderer3D: MSAASampleCount={} exceeds driver cap {}. Clamping.",
                              requested, maxSamples);
                settings.Deferred.MSAASampleCount = maxSamples;
            }
        }

        // Detect a RenderingPath switch and rebuild the graph topology
        // BEFORE touching the Forward+ mode / culling toggles below so that
        // downstream code always observes a graph whose registered pass
        // list matches the active path. RGraph must exist — if we're called
        // pre-Init (defensive), skip the rebuild and let SetupRenderGraph
        // do the first configure.
        // Also detect ActiveAOTechnique changes so that
        // the conditional AO-pass registration in ConfigureRenderGraph
        // reflects the newly selected technique without waiting for a path
        // switch.
        const bool pathChanged = settings.Path != s_Data.ActiveGraphPath;
        const bool aoTechniqueChanged =
            s_Data.PostProcess.ActiveAOTechnique != s_Data.ActiveGraphAOTechnique;
        // ...and only once the graph's passes exist. An Init at a 0x0
        // framebuffer leaves them unmade until the first non-zero resize,
        // whose deferred SetupRenderGraph configures the graph for the
        // settings in force then; configuring before that registered null
        // passes and crashed (a packaged runtime opening its start scene
        // from a window that started at 0x0, #1906).
        if (s_Data.RGraph && IsInitialized() && (pathChanged || aoTechniqueChanged))
        {
            ConfigureRenderGraph(settings.Path);
        }

        // Sync culling toggles
        // Observer camera (#726) first: SetCullingCameraFrozen snapshots the
        // camera on the false->true edge, so it has to see the transition rather
        // than a value that has already been mirrored somewhere else.
        SetCullingCameraFrozen(settings.ObserverCameraEnabled);
        EnableFrustumCulling(settings.FrustumCullingEnabled);
        EnableOcclusionCulling(settings.OcclusionCullingEnabled);
        EnableHZBOcclusionCulling(settings.HZBOcclusionCullingEnabled);

        // Sync Forward+ settings
        auto& fplus = *s_Data.ForwardPlus;
        switch (settings.Path)
        {
            case RenderingPath::Forward:
                if (settings.ForwardPlusAutoSwitch)
                {
                    fplus.SetMode(ForwardPlusMode::Auto);
                    fplus.SetLightCountThreshold(settings.ForwardPlusLightThreshold);
                    fplus.SetLightCountThresholdDown(settings.ForwardPlusLightThresholdDown);
                }
                else
                {
                    fplus.SetMode(ForwardPlusMode::Never);
                }
                break;
            case RenderingPath::ForwardPlus:
                fplus.SetMode(ForwardPlusMode::Always);
                break;
            case RenderingPath::Deferred:
                // Deferred reuses the Forward+ tile-culling compute to build
                // per-tile light lists; the G-Buffer lighting shader samples
                // those same SSBOs. Forcing ForwardPlusMode::Always here
                // guarantees the tile classification runs every frame while
                // the scene pipeline is operating in Deferred mode.
                fplus.SetMode(ForwardPlusMode::Always);
                break;
        }

        // Depth prepass: settings-derived (see ComputeSettingsDerivedDepthPrepass
        // for why Forward+/Deferred force it on). Shared with the MCP
        // depthprepass lever's 'auto' token, so the two can't drift.
        EnableDepthPrepass(ComputeSettingsDerivedDepthPrepass());

        fplus.SetDebugVisualization(settings.ForwardPlusDebugHeatmap);

        // The pipelines the first frame under these settings draws with are
        // requested now (#1669), from the passes' own declarations, instead of
        // at that frame's first draws: a path switch, MSAA, a quality tier or a
        // scene open reaches the backend's precache a frame (or a whole load)
        // early. Between frames only: inside one the frame's own compile is
        // about to do it with the submitted content in view.
        if (s_Data.RGraph && s_Data.Pipeline && !s_Data.PhysicalFrame.InScene)
            s_Data.Pipeline->PredeclareDraws(s_Data);
    }

    void Renderer3D::RequestRenderGraphRebuild()
    {
        if (s_Data.Pipeline)
            s_Data.Pipeline->InvalidateBlackboardCache();
        if (s_Data.RGraph)
            s_Data.RGraph->InvalidateBuildFrameGraphCache();
    }

    bool Renderer3D::IsVisibleInFrustum(const Ref<Mesh>& mesh, const glm::mat4& transform)
    {
        if (!s_Data.FrustumCullingEnabled)
            return true;

        BoundingSphere sphere = mesh->GetTransformedBoundingSphere(transform);
        sphere.Radius *= 1.3f;

        return s_Data.View.ViewFrustum.IsBoundingSphereVisible(sphere);
    }

    bool Renderer3D::IsVisibleInFrustum(const BoundingSphere& sphere)
    {
        if (!s_Data.FrustumCullingEnabled)
            return true;

        BoundingSphere expandedSphere = sphere;
        expandedSphere.Radius *= 1.3f;

        return s_Data.View.ViewFrustum.IsBoundingSphereVisible(expandedSphere);
    }

    bool Renderer3D::IsVisibleInFrustum(const BoundingBox& box)
    {
        if (!s_Data.FrustumCullingEnabled)
            return true;

        return s_Data.View.ViewFrustum.IsBoundingBoxVisible(box);
    }
} // namespace OloEngine
