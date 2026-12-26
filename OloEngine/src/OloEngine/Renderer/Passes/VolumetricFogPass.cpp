#include "OloEnginePCH.h"
#include "OloEngine/Renderer/RenderGraphOutOfBand.h"
#include "OloEngine/Renderer/Passes/VolumetricFogPass.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"

#include "OloEngine/Renderer/CameraRelative.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/LightCulling/ClusteredLighting.h"
#include "OloEngine/Renderer/MemoryBarrierFlags.h"
#include "OloEngine/Renderer/MountainShadeMap.h"
#include "OloEngine/Renderer/RGBuilder.h"
#include "OloEngine/Renderer/RGCommandContext.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"

#include <algorithm>
#include <cmath>

namespace OloEngine
{
    VolumetricFogPass::VolumetricFogPass()
    {
        OLO_PROFILE_FUNCTION();
        SetName("VolumetricFogPass");
        SetPassWorkType(PassWorkType::Compute);
        SetAsyncComputeCandidate(true);
        // No NeverCull (#1331): the integrated volume is the FroxelFogVolume
        // publication FogRenderPass consumes, so reachability keeps this pass
        // exactly while the fog composite reads it.
    }

    void VolumetricFogPass::Init(const FramebufferSpecification& spec)
    {
        OLO_PROFILE_FUNCTION();

        m_FramebufferSpec = spec;

        m_ScatterShader = ComputeShader::Create("assets/shaders/compute/FroxelFogScatter.comp");
        m_IntegrateShader = ComputeShader::Create("assets/shaders/compute/FroxelFogIntegrate.comp");
        if (!m_ScatterShader || !m_ScatterShader->IsValid() ||
            !m_IntegrateShader || !m_IntegrateShader->IsValid())
        {
            OLO_CORE_ERROR("VolumetricFogPass: Failed to load froxel fog compute shaders");
        }

        Texture3DSpecification volumeSpec;
        volumeSpec.Width = kVolumeWidth;
        volumeSpec.Height = kVolumeHeight;
        volumeSpec.Depth = kVolumeDepth;
        volumeSpec.Format = Texture3DFormat::RGBA16F;
        m_ScatterVolume[0] = Texture3D::Create(volumeSpec);
        m_ScatterVolume[1] = Texture3D::Create(volumeSpec);
        m_IntegratedVolume = Texture3D::Create(volumeSpec);

        // OpenVDB-imported density volume placeholder (#724) — 1x1x1 R32F,
        // zero-initialized, bound whenever no FogVolumeShape::Texture3D
        // entity has a resolved volume this frame.
        Texture3DSpecification densityPlaceholderSpec;
        densityPlaceholderSpec.Width = 1;
        densityPlaceholderSpec.Height = 1;
        densityPlaceholderSpec.Depth = 1;
        densityPlaceholderSpec.Format = Texture3DFormat::R32F;
        m_DensityVolumePlaceholder = Texture3D::Create(densityPlaceholderSpec);
        if (m_DensityVolumePlaceholder)
        {
            const f32 zero = 0.0f;
            // A failed upload is logged by SetData; the placeholder is then unwritten.
            (void)m_DensityVolumePlaceholder->SetData(&zero, sizeof(zero));
        }

        m_FroxelUBO = UniformBuffer::Create(
            UBOStructures::FroxelFogUBO::GetSize(),
            ShaderBindingLayout::UBO_FROXEL_FOG);

        m_HistoryValid = false;
        m_PrevViewProjectionValid = false;

        OLO_CORE_INFO("VolumetricFogPass: Initialized {}x{}x{} froxel fog volume",
                      kVolumeWidth, kVolumeHeight, kVolumeDepth);
    }

    void VolumetricFogPass::Setup(RGBuilder& builder, FrameBlackboard& blackboard)
    {
        RenderGraphNode::Setup(builder, blackboard);

        if (!m_Enabled)
            return;

        // The clustered light lists are dispatched inline inside
        // SceneRenderPass::Execute and captured here (the SSBOs are not graph
        // resources); the scatter samples the DDGI volume; the integrated
        // volume is published for FogRenderPass (#1331).
        builder.ConsumePublication(RGOutOfBandBoundaries::ForwardPlusLightClusters);
        builder.ReadOutOfBand(RGOutOfBandBoundaries::DDGIProbeVolume);
        builder.Publish(RGOutOfBandBoundaries::FroxelFogVolume);

        // Shadow inputs: sun visibility (CSM) + local-light visibility (atlas)
        if (blackboard.Shadows.ShadowMapCSM.IsValid())
        {
            [[maybe_unused]] const auto csmRead = builder.Read(blackboard.Shadows.ShadowMapCSM, RGReadUsage::ShaderSample);
        }
        if (blackboard.Shadows.ShadowMapAtlas.IsValid())
        {
            [[maybe_unused]] const auto atlasRead = builder.Read(blackboard.Shadows.ShadowMapAtlas, RGReadUsage::ShaderSample);
        }

        // Publish the pass-owned froxel volumes into the graph so they appear
        // in RenderGraph::GetRegisteredResources() (issue #607) — previously
        // only the dedicated olo_froxel_fog_probe tool could see them, so a
        // scatter-vs-integrate defect could not be bisected with slice
        // captures. Import-only, the FluidIntermediatesPass pattern: the
        // compute chain writes them as images and FogRenderPass samples the
        // integrated volume at engine slot 53, so no Read/Write declaration
        // changes ordering or culling. The volumes are genuine 3D textures
        // (Kind::Texture3D, DepthOrLayers = depth); capture tools address one
        // z-slice via 'layer'. Both scatter pings are imported under stable
        // names — "current" flips every frame (temporal history), the same
        // reason the DDGI atlases import per-ping. Ids are created once in
        // Init and never change, so no fingerprint hashing is needed.
        const auto importVolume = [&builder](const char* name, const Ref<Texture3D>& volume)
        {
            if (!volume)
                return;
            RGResourceDesc desc = RGResourceDesc::FromHandleKind(RGResourceHandle::Kind::Texture3D, name);
            desc.Format = RGResourceFormat::RGBA16Float;
            desc.Width = kVolumeWidth;
            desc.Height = kVolumeHeight;
            desc.DepthOrLayers = kVolumeDepth;
            [[maybe_unused]] const RGTextureHandle handle = builder.ImportTextureHandle(name, volume->GetRHIHandle(), desc);
        };
        importVolume("FroxelFogScatter0", m_ScatterVolume[0]);
        importVolume("FroxelFogScatter1", m_ScatterVolume[1]);
        importVolume("FroxelFogIntegrated", m_IntegratedVolume);
    }

    void VolumetricFogPass::Execute(RGCommandContext& context)
    {
        auto prepared = PrepareParallelRecording(context);
        if (prepared.Record)
            prepared.Record(context);
        if (prepared.Publish)
            prepared.Publish();
    }

    RGPreparedPass VolumetricFogPass::PrepareParallelRecording(RGCommandContext& context)
    {
        OLO_PROFILE_FUNCTION();

        (void)context;

        m_RanThisFrame = false;

        if (!m_Enabled || !IsReadyForExecution() ||
            !m_ScatterVolume[0] || !m_ScatterVolume[1] || !m_IntegratedVolume)
        {
            return {};
        }

        const auto& fog = Renderer3D::GetFogSettings();

        // Camera basis. Renderer3D::GetViewMatrix() is the WORLD view; every
        // GPU-side position this pass touches (cluster lights, shadow
        // matrices) is render-RELATIVE (issue #429), so build the relative
        // view for the froxel unproject and keep the absolute VP for the
        // temporal reprojection of absolute-world positions.
        const glm::mat4 viewWorld = Renderer3D::GetViewMatrix();
        const glm::mat4 projection = Renderer3D::GetProjectionMatrix();
        const glm::vec3 renderOrigin = Renderer3D::GetRenderOrigin();
        const glm::mat4 viewRelative = MakeViewRelative(viewWorld, renderOrigin);
        const glm::mat4 viewProjectionAbsolute = projection * viewWorld;

        f32 cameraNear = 0.1f;
        f32 cameraFar = 1000.0f;
        ClusteredLighting::ExtractClipPlanes(projection, cameraNear, cameraFar);

        // The fog volume spans [cameraNear, fogFar]: deep enough to carry the
        // atmosphere, shallow enough that 64 exponential slices stay dense.
        const f32 fogFar = std::min(std::clamp(fog.End, 20.0f, 500.0f), cameraFar);
        const f32 fogNear = std::max(cameraNear, ClusteredLighting::kMinNearPlane);

        // Upload the froxel UBO.
        // A8 seam, shader-reconstruction flavour: the scatter compute builds
        // froxel ndc by GL-shaped `*2-1` math and reprojects history through
        // PrevViewProjection's `.xy*0.5+0.5` — so the inverse is recomputed
        // from the ROW-flipped projection (never the rasterizer form, never
        // invert-then-flip). InverseView is a rigid transform — untouched.
        UBOStructures::FroxelFogUBO ubo{};
        ubo.InverseView = glm::inverse(viewRelative);
        ubo.InverseProjection = RHI::AdjustedInverseForShaderReconstruction(projection);
        ubo.PrevViewProjection = RHI::AdjustProjectionForShaderReconstruction(
            m_PrevViewProjectionValid ? m_PrevViewProjection : viewProjectionAbsolute);
        ubo.Dims = glm::vec4(static_cast<f32>(kVolumeWidth), static_cast<f32>(kVolumeHeight),
                             static_cast<f32>(kVolumeDepth),
                             m_HistoryValid ? 0.9f : 0.0f);
        ubo.DepthParams = glm::vec4(fogNear, fogFar, std::log2(fogFar / fogNear),
                                    static_cast<f32>(m_FrameIndex));
        ubo.RenderOrigin = glm::vec4(renderOrigin, 1.0f);
        if (!m_RecordingFroxelUBO)
            m_RecordingFroxelUBO = UniformBuffer::Create(sizeof(ubo), ShaderBindingLayout::UBO_FROXEL_FOG);
        if (!m_RecordingForwardPlusUBO)
            m_RecordingForwardPlusUBO = UniformBuffer::Create(sizeof(UBOStructures::ForwardPlusUBO), ShaderBindingLayout::UBO_FORWARD_PLUS);
        const auto lighting = Renderer3D::GetForwardPlus().CaptureShadingBindings();
        m_RecordingFroxelUBO->SetData(&ubo, sizeof(ubo));
        m_RecordingForwardPlusUBO->SetData(&lighting.Parameters, sizeof(lighting.Parameters));
        m_RecordingFroxelUBO->PrepareForParallelRead();
        m_RecordingForwardPlusUBO->PrepareForParallelRead();

        // Shadow maps (compute-local sampler units 0/1; placeholders keep the
        // declared samplers valid when no real map exists this frame)
        auto& shadowMap = Renderer3D::GetShadowMap();
        const RHI::ResourceHandle csmID = shadowMap.GetCSMHandle().IsValid()
                                              ? shadowMap.GetCSMHandle()
                                              : ShadowMap::GetCSMPlaceholderHandle();
        const RHI::ResourceHandle atlasID = shadowMap.GetAtlasHandle().IsValid()
                                                ? shadowMap.GetAtlasHandle()
                                                : ShadowMap::GetAtlasPlaceholderHandle();
        const u32 historyIndex = 1u - m_CurrentScatter;

        const auto densityVolume = Renderer3D::GetFogVolumeDensityTexture();
        const auto densityVolumeID = densityVolume ? densityVolume->GetRHIHandle() : m_DensityVolumePlaceholder->GetRHIHandle();
        const auto scatterID = m_ScatterVolume[m_CurrentScatter]->GetRHIHandle();
        const auto historyID = m_ScatterVolume[historyIndex]->GetRHIHandle();
        const auto integratedID = m_IntegratedVolume->GetRHIHandle();
        RGPreparedPass prepared;
        prepared.Resources = { { csmID, false }, { atlasID, false }, { densityVolumeID, false }, { historyID, false }, { scatterID, true }, { integratedID, true }, { m_RecordingFroxelUBO->GetRHIHandle(), false }, { m_RecordingForwardPlusUBO->GetRHIHandle(), false } };
        prepared.Resources.Add({ m_FroxelUBO->GetRHIHandle(), true });
        for (const auto& buffer : lighting.Buffers)
            if (buffer)
                prepared.Resources.Add({ buffer->GetRHIHandle(), false });
        prepared.Record = [this, csmID, atlasID, densityVolumeID, scatterID, historyID, integratedID, lighting](RGCommandContext&)
        {
            m_RecordingFroxelUBO->Bind();
            m_RecordingForwardPlusUBO->Bind();
            for (const auto& buffer : lighting.Buffers)
                if (buffer)
                    buffer->Bind();
            // --- Scatter (inject + light scattering + temporal) ---
            // SHADER FIRST. These three sampler binds used to precede it; the seam
            // forks on the program in flight, so bound ahead of the shader they would
            // take the slot-path fallback while the shader — a bindless variant
            // because its output image is converted — read offsets nobody wrote
            // (issue #691).
            m_ScatterShader->Bind();
            // The scatter takes the sun's shade from include/AtmosphereShading.glsl, and the
            // fluid composite has used this slot number since (issue #2173).
            MountainShadeMap::BindForShading();
            // Persistent: the shadow maps are renderer-owned (or fixed placeholders)
            // and the froxel volumes are pass-owned and double-buffered across frames,
            // so none comes from the graph's transient pool.
            // FroxelFogScatter.comp reads both of these as `sampler2DArrayShadow`, so
            // the descriptor has to carry the comparison state — the seam's default
            // SamplerDesc{} has Compare = Never and mints a compare-DISABLED handle,
            // which makes that read undefined (it lands on "unshadowed" in practice,
            // so the fog was silently unshadowed rather than visibly broken). Found
            // while chasing the same defect in the material path; see
            // HeapBinding::ShadowDepthSampler.
            //
            // Sub-pass brackets (issue #720) isolate Scatter's and Integrate's GPU-ms
            // under GPUPassTimerPool's "VolumetricFogPass" bracket, needed to measure
            // the thread-group swizzle adopted in each shader independently.
            auto* gpuSubTimers = RenderCommand::IsRecordingParallelItem() ? nullptr : &GPUPassTimerPool::GetInstance();
            if (gpuSubTimers)
                gpuSubTimers->BeginSubPass("FroxelFogScatter");
            const RHI::SamplerDesc shadowSampler = HeapBinding::ShadowDepthSampler(true);
            HeapBinding::BindTextureOrOffset(0, csmID, RHI::HeapSlotLifetime::Persistent, shadowSampler,
                                             RHI::NullSamplerKind::Texture2DArrayShadow);
            HeapBinding::BindTextureOrOffset(1, atlasID, RHI::HeapSlotLifetime::Persistent, shadowSampler,
                                             RHI::NullSamplerKind::Texture2DArrayShadow);
            HeapBinding::BindTextureOrOffset(2, historyID,
                                             RHI::HeapSlotLifetime::Persistent);
            // OpenVDB-imported density volume (#724), compute-local unit 3 —
            // Renderer3D-owned (an asset's Texture3D) or the pass-owned
            // placeholder, neither acquired from RenderGraph's per-frame
            // transient pool, so Persistent — same reasoning as the shadow maps
            // just above.
            HeapBinding::BindTextureOrOffset(3, densityVolumeID, RHI::HeapSlotLifetime::Persistent);
            // Persistent: the froxel volumes are pass-owned and double-buffered across
            // frames for the temporal filter, not acquired from the transient pool.
            HeapBinding::BindImageOrOffset(0, scatterID, 0, true, 0,
                                           RHI::Access::StorageWrite, RHI::Format::RGBA16Float,
                                           RHI::HeapSlotLifetime::Persistent);
            HeapBinding::FlushOffsets();
            RenderCommand::DispatchCompute((kVolumeWidth + 3) / 4, (kVolumeHeight + 3) / 4, (kVolumeDepth + 3) / 4);
            RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderImageAccess | MemoryBarrierFlags::TextureFetch);
            if (gpuSubTimers)
                gpuSubTimers->EndSubPass();

            // --- Integrate (front-to-back accumulation per column) ---
            if (gpuSubTimers)
                gpuSubTimers->BeginSubPass("FroxelFogIntegrate");
            m_IntegrateShader->Bind();
            // Pass-owned froxel volume sampled as a texture — Persistent, same as above.
            HeapBinding::BindTextureOrOffset(0, scatterID,
                                             RHI::HeapSlotLifetime::Persistent);
            HeapBinding::BindImageOrOffset(0, integratedID, 0, true, 0,
                                           RHI::Access::StorageWrite, RHI::Format::RGBA16Float,
                                           RHI::HeapSlotLifetime::Persistent);
            HeapBinding::FlushOffsets();
            RenderCommand::DispatchCompute((kVolumeWidth + 7) / 8, (kVolumeHeight + 7) / 8, 1);
            // The composite pass samples the integrated volume as a texture.
            RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderImageAccess | MemoryBarrierFlags::TextureFetch);
            m_IntegrateShader->Unbind();
            if (gpuSubTimers)
                gpuSubTimers->EndSubPass();

            for (const auto& buffer : lighting.Buffers)
                if (buffer)
                    buffer->Unbind();
        };
        prepared.Publish = [this, fogNear, fogFar, viewRelative, projection, renderOrigin, ubo, historyIndex, viewProjectionAbsolute]
        {
            RGOutOfBand::Note(RGOutOfBandBoundaries::FroxelFogVolume, RGOutOfBandAccess::Write);
            m_FroxelUBO->SetData(&ubo, sizeof(ubo));
            m_FroxelUBO->Bind();

            // Publish the froxel mapping this dispatch used (issue #607). Recorded
            // BEFORE the ping-pong swap below, so ScatterTextureID is the volume the
            // scatter dispatch just WROTE, not the one that becomes history next
            // frame — a probe reading the other buffer would silently answer from
            // the previous frame's scattering.
            m_VolumeState.Valid = true;
            m_VolumeState.DimX = kVolumeWidth;
            m_VolumeState.DimY = kVolumeHeight;
            m_VolumeState.DimZ = kVolumeDepth;
            m_VolumeState.Near = fogNear;
            m_VolumeState.Far = fogFar;
            m_VolumeState.LogFarOverNear = std::log2(fogFar / fogNear);
            m_VolumeState.View = viewRelative;
            m_VolumeState.InverseView = ubo.InverseView;
            m_VolumeState.Projection = projection;
            m_VolumeState.InverseProjection = ubo.InverseProjection;
            m_VolumeState.RenderOrigin = renderOrigin;
            m_VolumeState.ScatterTextureID = m_ScatterVolume[m_CurrentScatter]->GetRHIHandle();
            m_VolumeState.IntegratedTextureID = m_IntegratedVolume->GetRHIHandle();

            // Bookkeeping for the next frame
            m_CurrentScatter = historyIndex;
            m_HistoryValid = true;
            m_PrevViewProjection = viewProjectionAbsolute;
            m_PrevViewProjectionValid = true;
            ++m_FrameIndex;
            m_RanThisFrame = true;
            m_RanFrameSerial = RGOutOfBand::GetFrameSerial();
        };
        return prepared;
    }

    void VolumetricFogPass::UploadDisabledUBO()
    {
        if (!m_FroxelUBO)
            return;

        UBOStructures::FroxelFogUBO ubo{};
        ubo.RenderOrigin = glm::vec4(0.0f); // w = 0 -> froxel path disabled
        m_FroxelUBO->SetData(&ubo, sizeof(ubo));
        m_FroxelUBO->Bind();

        // A disabled frame also invalidates the temporal history: the next
        // enabled frame must not reproject against a stale volume.
        m_HistoryValid = false;
        m_PrevViewProjectionValid = false;
    }

    void VolumetricFogPass::SetupFramebuffer(u32 width, u32 height)
    {
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
    }

    void VolumetricFogPass::ResizeFramebuffer(u32 width, u32 height)
    {
        // The froxel volume is fixed-resolution (screen-decoupled); only the
        // spec bookkeeping follows the viewport.
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
    }
} // namespace OloEngine
