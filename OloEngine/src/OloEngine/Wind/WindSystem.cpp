#include "OloEnginePCH.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Wind/WindSystem.h"
#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/Texture3D.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/MemoryBarrierFlags.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"

#include <algorithm>

namespace OloEngine
{
    WindSystem::WindSystemData WindSystem::s_Data;

    // Voxels per axis of the allocated volume, the most a scene can ask for.
    static constexpr u32 kVolumeSize = 128;

    void WindSystem::Init()
    {
        OLO_PROFILE_FUNCTION();

        if (s_Data.m_Initialized)
        {
            OLO_CORE_WARN("WindSystem::Init called when already initialized");
            return;
        }

        // No frame from a previous lifecycle can supply valid wind history.
        s_Data = WindSystemData{};

        // Create the turbulence volume (RGBA16F)
        Texture3DSpecification spec;
        spec.Width = kVolumeSize;
        spec.Height = kVolumeSize;
        spec.Depth = kVolumeSize;
        spec.Format = Texture3DFormat::RGBA16F;
        s_Data.m_WindField = Texture3D::Create(spec);

        // Create wind UBO at binding 15
        s_Data.m_WindUBO = UniformBuffer::Create(WindUBOData::GetSize(), ShaderBindingLayout::UBO_WIND);

        // Load the wind generation compute shader
        s_Data.m_GenerateShader = ComputeShader::Create("assets/shaders/compute/Wind_Generate.comp");

        // Verify all resources were created successfully
        if (!s_Data.m_WindField || !s_Data.m_WindUBO || !s_Data.m_GenerateShader)
        {
            OLO_CORE_ERROR("WindSystem::Init failed — one or more GPU resources could not be created");
            s_Data.m_GenerateShader = nullptr;
            s_Data.m_WindField = nullptr;
            s_Data.m_WindUBO = nullptr;
            return;
        }

        s_Data.m_Initialized = true;

        // A consumer before the first update must see disabled wind.
        s_Data.m_WindUBO->SetData(&s_Data.m_GPUData, WindUBOData::GetSize());

        // Keep the registered shader alive for repair by name.
        if (!s_Data.m_GenerateShader->IsValid())
        {
            OLO_CORE_WARN("Wind turbulence disabled until Wind_Generate reloads successfully");
            return;
        }

        OLO_CORE_INFO("WindSystem initialized ({0}^3 RGBA16F turbulence volume)", kVolumeSize);
    }

    void WindSystem::Shutdown()
    {
        OLO_PROFILE_FUNCTION();

        s_Data = WindSystemData{};

        OLO_CORE_INFO("WindSystem shut down");
    }

    bool WindSystem::IsInitialized()
    {
        OLO_PROFILE_FUNCTION();

        return s_Data.m_Initialized;
    }

    void WindSystem::Update(const WindSettings& settings, const glm::vec3& cameraPos, f32 time, f32 prevTime)
    {
        OLO_PROFILE_FUNCTION();

        if (!s_Data.m_Initialized)
        {
            return;
        }

        s_Data.m_Time = time;
        const auto field = WindField::From(settings, time);

        // Compute grid AABB centered on camera
        f32 halfSize = settings.GridWorldSize * 0.5f;
        glm::vec3 gridMin = cameraPos - glm::vec3(halfSize);

        // Clamp resolution to the allocated texture size
        u32 resolvedResolution = std::min(settings.GridResolution, kVolumeSize);
        if (resolvedResolution == 0)
        {
            OLO_CORE_ERROR("WindSystem::Update — GridResolution is 0, using minimum of 1");
            resolvedResolution = 1;
        }

        // Pack UBO data. Without its generator the volume cannot be read; the
        // sustained wind and its gusts do not need it.
        const bool turbulent = settings.Enabled && settings.TurbulenceIntensity > 0.0f && field.Speed > 0.0f &&
                               s_Data.m_GenerateShader->IsValid();
        const auto oldGPU = s_Data.m_GPUData;
        auto& gpu = s_Data.m_GPUData;
        gpu.DirectionAndSpeed = glm::vec4(field.Direction, field.Speed);
        gpu.GustAndTurbulence = glm::vec4(field.GustStrength, field.GustFrequency,
                                          turbulent ? settings.TurbulenceIntensity : 0.0f, settings.TurbulenceScale);
        gpu.GridMinAndSize = glm::vec4(gridMin, settings.GridWorldSize);
        gpu.TimeAndFlags = glm::vec4(time,
                                     settings.Enabled ? 1.0f : 0.0f,
                                     static_cast<f32>(resolvedResolution),
                                     prevTime);

        s_Data.m_FoliageHistoryValid = s_Data.m_HasPreviousUpdate &&
                                       Math::BitwiseEqual(oldGPU.DirectionAndSpeed, gpu.DirectionAndSpeed) &&
                                       Math::BitwiseEqual(oldGPU.GustAndTurbulence, gpu.GustAndTurbulence) &&
                                       Math::BitwiseEqual(oldGPU.TimeAndFlags.y, gpu.TimeAndFlags.y);
        s_Data.m_HasPreviousUpdate = true;

        // Upload UBO
        s_Data.m_WindUBO->SetData(&gpu, WindUBOData::GetSize());
        s_Data.m_TurbulenceStale = turbulent;
    }

    void WindSystem::PrepareTurbulence()
    {
        OLO_PROFILE_FUNCTION();

        if (!s_Data.m_Initialized || !s_Data.m_TurbulenceStale || !s_Data.m_GenerateShader->IsValid())
        {
            return;
        }
        s_Data.m_TurbulenceStale = false;
        ++s_Data.m_TurbulenceGenerations;

        const auto& gpu = s_Data.m_GPUData;
        const auto resolution = static_cast<u32>(gpu.TimeAndFlags.z);

        s_Data.m_GenerateShader->Bind();

        // Generation parameters. Formerly bare uniforms driven by
        // ComputeShader::Set*, which GLSL-for-Vulkan cannot express and whose
        // Set* is a deliberate no-op on that route — one std140 refill per
        // generation instead (issue #691).
        if (!s_Data.m_GenerateUBO)
        {
            s_Data.m_GenerateUBO = UniformBuffer::Create(UBOStructures::WindGenerateUBO::GetSize(),
                                                         ShaderBindingLayout::UBO_WIND_GENERATE);
        }
        UBOStructures::WindGenerateUBO genParams{};
        genParams.GridMin = glm::vec3(gpu.GridMinAndSize);
        genParams.GridWorldSize = gpu.GridMinAndSize.w;
        genParams.WindSpeed = gpu.DirectionAndSpeed.w;
        genParams.GridResolution = static_cast<i32>(resolution);
        genParams.TurbulenceIntensity = gpu.GustAndTurbulence.z;
        genParams.TurbulenceScale = gpu.GustAndTurbulence.w;
        genParams.Time = gpu.TimeAndFlags.x;
        s_Data.m_GenerateUBO->SetData(&genParams, sizeof(genParams));
        s_Data.m_GenerateUBO->Bind();

        // Bind the volume as image for writing (unit 0, mip 0, layered for 3D)
        // Persistent: the volume is a system-owned 3D texture that outlives every
        // frame, so its descriptor is memoised rather than re-minted each tick.
        HeapBinding::BindImageOrOffset(0, s_Data.m_WindField->GetRHIHandle(), 0, true, 0,
                                       RHI::Access::StorageWrite, RHI::Format::RGBA16Float,
                                       RHI::HeapSlotLifetime::Persistent);
        HeapBinding::FlushOffsets();

        // A bracket of its own in the pass timings: the wind's whole GPU cost
        // outside the vertex stages that evaluate it.
        auto& gpuTimers = GPUPassTimerPool::GetInstance();
        const bool timed = !gpuTimers.IsPassOpen();
        if (timed)
            gpuTimers.BeginPass("WindTurbulence");

        // Dispatch: local_size(8,8,8) → ceil(resolution/8) groups per axis
        u32 groups = (resolution + 7) / 8;
        RenderCommand::DispatchCompute(groups, groups, groups);

        if (timed)
            gpuTimers.EndPass();

        // Barrier: ensure all image stores complete before consumers sample
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderImageAccess | MemoryBarrierFlags::TextureFetch);

        BindWindTexture();
    }

    void WindSystem::BindWindTexture()
    {
        OLO_PROFILE_FUNCTION();

        if (s_Data.m_Initialized && s_Data.m_GenerateShader->IsValid())
        {
            s_Data.m_WindField->Bind(ShaderBindingLayout::TEX_WIND_FIELD);
        }
    }

    glm::vec3 WindSystem::GetWindAtPoint(const WindSettings& settings,
                                         const glm::vec3& worldPos,
                                         f32 time)
    {
        OLO_PROFILE_FUNCTION();

        return WindField::From(settings, time).VelocityAt(worldPos);
    }
} // namespace OloEngine
