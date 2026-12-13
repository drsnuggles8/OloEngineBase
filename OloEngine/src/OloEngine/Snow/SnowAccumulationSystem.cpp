#include "OloEnginePCH.h"
#include "OloEngine/Snow/SnowAccumulationSystem.h"
#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/MemoryBarrierFlags.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"

#include <algorithm>
#include <cmath>

namespace OloEngine
{
    static constexpr u32 kSnowDepthResolution = 2048;

    SnowAccumulationSystem::SnowAccumulationData SnowAccumulationSystem::s_Data;

    void SnowAccumulationSystem::Init()
    {
        OLO_PROFILE_FUNCTION();

        if (s_Data.m_Initialized)
        {
            OLO_CORE_WARN("SnowAccumulationSystem::Init called when already initialized");
            return;
        }

        // Create R32F snow depth texture
        TextureSpecification spec;
        spec.Width = kSnowDepthResolution;
        spec.Height = kSnowDepthResolution;
        spec.Format = ImageFormat::R32F;
        spec.GenerateMips = false;
        // BindSnowDepthImageUint views it as R32UI for the feed's atomic CAS.
        spec.MutableFormat = true;

        s_Data.m_SnowDepthTexture = Texture2D::Create(spec);
        s_Data.m_TextureResolution = kSnowDepthResolution;

        // Create accumulation UBO at binding 16
        s_Data.m_AccumulationUBO = UniformBuffer::Create(
            SnowAccumulationUBOData::GetSize(),
            ShaderBindingLayout::UBO_SNOW_ACCUMULATION);

        // Load compute shaders
        s_Data.m_AccumulateShader = ComputeShader::Create("assets/shaders/compute/Snow_Accumulate.comp");
        s_Data.m_ClearShader = ComputeShader::Create("assets/shaders/compute/Snow_Clear.comp");
        s_Data.m_DeformShader = ComputeShader::Create("assets/shaders/compute/Snow_Deform.comp");

        // Create deformer SSBO (binding 7) — start with space for 64 stamps
        constexpr u32 initialStampCapacity = 64;
        constexpr u32 stampSize = 2 * sizeof(glm::vec4); // 32 bytes per stamp
        s_Data.m_DeformerSSBO = StorageBuffer::Create(
            initialStampCapacity * stampSize,
            ShaderBindingLayout::SSBO_SNOW_DEFORMERS);

        // Verify all resources were created successfully
        if (!s_Data.m_SnowDepthTexture || !s_Data.m_AccumulationUBO ||
            !s_Data.m_AccumulateShader || !s_Data.m_ClearShader || !s_Data.m_DeformShader ||
            !s_Data.m_DeformerSSBO)
        {
            OLO_CORE_ERROR("SnowAccumulationSystem::Init failed — one or more GPU resources could not be created");
            s_Data.m_AccumulateShader = nullptr;
            s_Data.m_ClearShader = nullptr;
            s_Data.m_DeformShader = nullptr;
            s_Data.m_SnowDepthTexture = nullptr;
            s_Data.m_AccumulationUBO = nullptr;
            s_Data.m_DeformerSSBO = nullptr;
            return;
        }

        s_Data.m_UndisturbedDepth = 0.0f;
        s_Data.m_NeedsClear = true;
        s_Data.m_Initialized = true;

        OLO_CORE_INFO("SnowAccumulationSystem initialized (2048x2048 R32F snow depth)");
    }

    void SnowAccumulationSystem::Shutdown()
    {
        OLO_PROFILE_FUNCTION();

        s_Data.m_AccumulateShader = nullptr;
        s_Data.m_ClearShader = nullptr;
        s_Data.m_DeformShader = nullptr;
        s_Data.m_SnowDepthTexture = nullptr;
        s_Data.m_AccumulationUBO = nullptr;
        s_Data.m_ComputeParamsUBO = nullptr;
        s_Data.m_DeformerSSBO = nullptr;

        s_Data.m_Initialized = false;

        OLO_CORE_INFO("SnowAccumulationSystem shut down");
    }

    bool SnowAccumulationSystem::IsInitialized()
    {
        OLO_PROFILE_FUNCTION();

        return s_Data.m_Initialized;
    }

    void SnowAccumulationSystem::ComputeClipmapMatrices(
        const glm::vec3& center,
        const SnowAccumulationSettings& settings)
    {
        OLO_PROFILE_FUNCTION();

        auto& gpu = s_Data.m_GPUData;
        u32 numRings = std::clamp(settings.NumClipmapRings, 1u, SnowAccumulationUBOData::MAX_CLIPMAP_RINGS);
        f32 baseExtent = settings.ClipmapExtent;
        f32 resolution = static_cast<f32>(s_Data.m_TextureResolution);

        for (u32 ring = 0; ring < numRings; ++ring)
        {
            // Each ring doubles in extent
            f32 extent = baseExtent * static_cast<f32>(1u << ring);
            f32 halfExtent = extent * 0.5f;

            // Texel snapping: snap center to texel grid to prevent shimmer
            f32 texelSize = extent / resolution;
            f32 snappedX = std::floor(center.x / texelSize) * texelSize;
            f32 snappedZ = std::floor(center.z / texelSize) * texelSize;

            // Top-down orthographic projection (Y-up)
            glm::mat4 orthoProj = glm::ortho(
                -halfExtent, halfExtent,
                -halfExtent, halfExtent,
                -500.0f, 500.0f); // Large near/far for tall terrain

            // View: look straight down from above the snapped center
            glm::mat4 view = glm::lookAt(
                glm::vec3(snappedX, 100.0f, snappedZ),
                glm::vec3(snappedX, 0.0f, snappedZ),
                glm::vec3(0.0f, 0.0f, -1.0f));

            gpu.ClipmapViewProj[ring] = orthoProj * view;
            gpu.ClipmapCenterAndExtent[ring] = glm::vec4(snappedX, snappedZ, extent, 1.0f / extent);
        }
    }

    f32 SnowAccumulationSystem::AdvanceUndisturbedDepth(f32 previous, const SnowAccumulationSettings& settings, f32 seconds)
    {
        if (!settings.Enabled)
            return previous;
        const f32 density = std::clamp(settings.SnowDensity, 0.0f, 1.0f);
        const f32 growth = settings.AccumulationRate * seconds * (1.0f - 0.7f * density);
        return std::max(0.0f, std::min(settings.MaxDepth, previous + growth) - settings.MeltRate * seconds);
    }

    void SnowAccumulationSystem::Update(
        const SnowAccumulationSettings& settings,
        const glm::vec3& cameraPos,
        Timestep dt)
    {
        OLO_PROFILE_FUNCTION();

        if (!s_Data.m_Initialized)
        {
            return;
        }

        // Update clipmap matrices
        ComputeClipmapMatrices(cameraPos, settings);

        // Pack UBO data
        auto& gpu = s_Data.m_GPUData;
        gpu.AccumulationParams = glm::vec4(
            settings.AccumulationRate,
            settings.MaxDepth,
            settings.MeltRate,
            settings.RestorationRate);
        gpu.DisplacementParams = glm::vec4(
            settings.DisplacementScale,
            settings.SnowDensity,
            settings.Enabled ? 1.0f : 0.0f,
            static_cast<f32>(std::clamp(settings.NumClipmapRings, 1u, SnowAccumulationUBOData::MAX_CLIPMAP_RINGS)));

        // Upload UBO
        s_Data.m_AccumulationUBO->SetData(&gpu, SnowAccumulationUBOData::GetSize());

        if (!settings.Enabled)
        {
            return; // UBO uploaded with Enabled=0; consumers will skip
        }

        // Clear depth buffer if needed (scene load, reset)
        if (s_Data.m_NeedsClear)
        {
            s_Data.m_ClearShader->Bind();
            // Persistent: the snow-depth clipmap is system-owned and lives across
            // frames, so its descriptors are memoised rather than ring-allocated.
            HeapBinding::BindImageOrOffset(0, s_Data.m_SnowDepthTexture->GetRHIHandle(), 0, false, 0,
                                           RHI::Access::StorageWrite, RHI::Format::R32Float,
                                           RHI::HeapSlotLifetime::Persistent);
            HeapBinding::FlushOffsets();
            u32 groups = (kSnowDepthResolution + 15) / 16;
            RenderCommand::DispatchCompute(groups, groups, 1);
            RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderImageAccess | MemoryBarrierFlags::TextureFetch);
            s_Data.m_NeedsClear = false;
        }

        // --- Dispatch Snow_Accumulate compute ---
        s_Data.m_AccumulateShader->Bind();

        // Accumulation parameters. Formerly bare uniforms driven by
        // ComputeShader::Set*, which GLSL-for-Vulkan cannot express and whose
        // Set* is a deliberate no-op on that route — one std140 refill per
        // dispatch instead (issue #691).
        //
        // Clipmap center and extent are ring 0 (innermost).
        const auto& ce = gpu.ClipmapCenterAndExtent[0];
        UBOStructures::SnowComputeUBO snowParams{};
        snowParams.ClipmapCenter = glm::vec2(ce.x, ce.y);
        snowParams.ClipmapExtent = ce.z;
        snowParams.Resolution = static_cast<i32>(s_Data.m_TextureResolution);
        snowParams.DeltaTime = static_cast<f32>(dt);
        snowParams.AccumulationRate = settings.AccumulationRate;
        snowParams.MaxDepth = settings.MaxDepth;
        snowParams.MeltRate = settings.MeltRate;
        snowParams.RestorationRate = settings.RestorationRate;
        snowParams.SnowDensity = settings.SnowDensity;
        snowParams.UndisturbedDepth = s_Data.m_UndisturbedDepth;
        UploadComputeParams(snowParams);

        HeapBinding::BindImageOrOffset(0, s_Data.m_SnowDepthTexture->GetRHIHandle(), 0, false, 0,
                                       RHI::Access::StorageReadWrite, RHI::Format::R32Float,
                                       RHI::HeapSlotLifetime::Persistent);
        HeapBinding::FlushOffsets();

        u32 accumGroups = (s_Data.m_TextureResolution + 15) / 16;
        RenderCommand::DispatchCompute(accumGroups, accumGroups, 1);
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderImageAccess | MemoryBarrierFlags::TextureFetch);

        s_Data.m_UndisturbedDepth = AdvanceUndisturbedDepth(s_Data.m_UndisturbedDepth, settings, snowParams.DeltaTime);
        s_Data.m_PrevClipmapCenter = cameraPos;
    }

    // Lazily create the shared compute-params UBO, upload and re-bind it.
    // The Bind() must follow the SetData: on the Vulkan route every SetData
    // mints a fresh arena address (ADR 0011 §4).
    void SnowAccumulationSystem::UploadComputeParams(const UBOStructures::SnowComputeUBO& params)
    {
        if (!s_Data.m_ComputeParamsUBO)
        {
            s_Data.m_ComputeParamsUBO = UniformBuffer::Create(UBOStructures::SnowComputeUBO::GetSize(),
                                                              ShaderBindingLayout::UBO_SNOW_COMPUTE);
        }
        s_Data.m_ComputeParamsUBO->SetData(&params, sizeof(params));
        s_Data.m_ComputeParamsUBO->Bind();
    }

    void SnowAccumulationSystem::SubmitDeformers(const glm::vec4* stamps, u32 count)
    {
        OLO_PROFILE_FUNCTION();

        if (!s_Data.m_Initialized || count == 0 || !stamps)
        {
            return;
        }

        constexpr u32 maxStampsPerDispatch = 64;
        constexpr u32 stampSize = 2 * sizeof(glm::vec4); // 32 bytes per stamp

        if (count > maxStampsPerDispatch)
        {
            OLO_CORE_WARN("SnowAccumulationSystem::SubmitDeformers — {} stamps exceed capacity ({}), truncating",
                          count, maxStampsPerDispatch);
        }

        u32 clampedCount = std::min(count, maxStampsPerDispatch);
        u32 dataSize = clampedCount * stampSize;

        // Upload stamp data to SSBO and bind
        s_Data.m_DeformerSSBO->SetData(stamps, dataSize);
        s_Data.m_DeformerSSBO->Bind();

        // Dispatch deformation compute
        s_Data.m_DeformShader->Bind();
        // Same shared block as the accumulate dispatch (issue #691).
        // The accumulate-only tail stays at its value-initialised zero here;
        // Snow_Deform.comp does not read it.
        const auto& ce = s_Data.m_GPUData.ClipmapCenterAndExtent[0];
        UBOStructures::SnowComputeUBO deformParams{};
        deformParams.ClipmapCenter = glm::vec2(ce.x, ce.y);
        deformParams.ClipmapExtent = ce.z;
        deformParams.Resolution = static_cast<i32>(s_Data.m_TextureResolution);
        deformParams.StampCount = static_cast<i32>(clampedCount);
        UploadComputeParams(deformParams);

        HeapBinding::BindImageOrOffset(0, s_Data.m_SnowDepthTexture->GetRHIHandle(), 0, false, 0,
                                       RHI::Access::StorageReadWrite, RHI::Format::R32Float,
                                       RHI::HeapSlotLifetime::Persistent);
        HeapBinding::FlushOffsets();

        u32 deformGroups = (s_Data.m_TextureResolution + 15) / 16;
        RenderCommand::DispatchCompute(deformGroups, deformGroups, 1);
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderImageAccess | MemoryBarrierFlags::TextureFetch);
    }

    void SnowAccumulationSystem::BindSnowDepthImage(u32 imageUnit)
    {
        OLO_PROFILE_FUNCTION();

        if (!s_Data.m_Initialized || !s_Data.m_SnowDepthTexture)
        {
            return;
        }
        HeapBinding::BindImageOrOffset(imageUnit, s_Data.m_SnowDepthTexture->GetRHIHandle(), 0, false, 0,
                                       RHI::Access::StorageReadWrite, RHI::Format::R32Float,
                                       RHI::HeapSlotLifetime::Persistent);
        HeapBinding::FlushOffsets();
    }

    void SnowAccumulationSystem::BindSnowDepthImageUint(u32 imageUnit)
    {
        OLO_PROFILE_FUNCTION();

        if (!s_Data.m_Initialized || !s_Data.m_SnowDepthTexture)
        {
            return;
        }
        // Bind as R32UI so the feed shader can use imageAtomicCompSwap for race-free float accumulation.
        // The float bits are reinterpreted as uint; the shader uses floatBitsToUint/uintBitsToFloat.
        // The SAME texture as BindSnowDepthImage above, viewed as R32UI. Under the
        // heap that is a genuinely different descriptor, not a different bind of one:
        // glGetImageHandleARB keys on the format, so the two get two heap slots and
        // the memo cache must (and does) tell them apart.
        HeapBinding::BindImageOrOffset(imageUnit, s_Data.m_SnowDepthTexture->GetRHIHandle(), 0, false, 0,
                                       RHI::Access::StorageReadWrite, RHI::Format::R32UInt,
                                       RHI::HeapSlotLifetime::Persistent);
        HeapBinding::FlushOffsets();
    }

    glm::vec4 SnowAccumulationSystem::GetClipmapParams()
    {
        OLO_PROFILE_FUNCTION();

        if (!s_Data.m_Initialized)
        {
            return glm::vec4(0.0f);
        }
        return s_Data.m_GPUData.ClipmapCenterAndExtent[0];
    }

    u32 SnowAccumulationSystem::GetTextureResolution()
    {
        OLO_PROFILE_FUNCTION();

        return s_Data.m_TextureResolution;
    }

    void SnowAccumulationSystem::BindSnowDepthTexture()
    {
        OLO_PROFILE_FUNCTION();

        if (s_Data.m_Initialized && s_Data.m_SnowDepthTexture)
        {
            s_Data.m_SnowDepthTexture->Bind(ShaderBindingLayout::TEX_SNOW_DEPTH);
        }
    }

    RHI::ResourceHandle SnowAccumulationSystem::GetSnowDepthTextureID()
    {
        OLO_PROFILE_FUNCTION();

        if (s_Data.m_Initialized && s_Data.m_SnowDepthTexture)
        {
            return s_Data.m_SnowDepthTexture->GetRHIHandle();
        }
        return RHI::NullResource;
    }

    RHI::ResourceHandle SnowAccumulationSystem::GetSnowDepthTextureHandle()
    {
        OLO_PROFILE_FUNCTION();

        if (s_Data.m_Initialized && s_Data.m_SnowDepthTexture)
        {
            return s_Data.m_SnowDepthTexture->GetRHIHandle();
        }
        return RHI::NullResource;
    }

    void SnowAccumulationSystem::Reset()
    {
        OLO_PROFILE_FUNCTION();

        s_Data.m_NeedsClear = true;
        s_Data.m_UndisturbedDepth = 0.0f;
    }
} // namespace OloEngine
