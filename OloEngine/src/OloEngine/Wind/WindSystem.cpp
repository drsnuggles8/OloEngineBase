#include "OloEnginePCH.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Wind/WindSystem.h"
#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/Texture3D.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/MemoryBarrierFlags.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"

#include <algorithm>
#include <cmath>

namespace OloEngine
{
    WindSystem::WindSystemData WindSystem::s_Data;

    static glm::vec3 NormalizeOrFallback(const glm::vec3& dir)
    {
        if (glm::dot(dir, dir) < 1e-8f)
        {
            return glm::vec3(1.0f, 0.0f, 0.0f);
        }
        return glm::normalize(dir);
    }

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

        // Create 3D wind-field texture (128³ RGBA16F)
        Texture3DSpecification spec;
        spec.Width = 128;
        spec.Height = 128;
        spec.Depth = 128;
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

        s_Data.m_AccumulatedTime = 0.0f;
        s_Data.m_Initialized = true;

        // Keep the registered shader alive for repair by name. Until then
        // even a consumer before the first update must see disabled wind.
        if (!s_Data.m_GenerateShader->IsValid())
        {
            s_Data.m_WindUBO->SetData(&s_Data.m_GPUData, WindUBOData::GetSize());
            OLO_CORE_WARN("Wind generation disabled until Wind_Generate reloads successfully");
            return;
        }

        OLO_CORE_INFO("WindSystem initialized (128^3 RGBA16F wind field)");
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

    void WindSystem::Update(const WindSettings& settings, const glm::vec3& cameraPos, Timestep dt)
    {
        OLO_PROFILE_FUNCTION();

        if (!s_Data.m_Initialized)
        {
            return;
        }

        s_Data.m_PrevAccumulatedTime = s_Data.m_AccumulatedTime;
        s_Data.m_AccumulatedTime += static_cast<f32>(dt);

        // Compute grid AABB centered on camera
        f32 halfSize = settings.GridWorldSize * 0.5f;
        glm::vec3 gridMin = cameraPos - glm::vec3(halfSize);

        // Safe-normalize direction (fallback to +X if zero-length)
        glm::vec3 safeDir = NormalizeOrFallback(settings.Direction);

        // Clamp resolution to the allocated texture size (128)
        constexpr u32 kTextureSize = 128;
        u32 resolvedResolution = std::min(settings.GridResolution, kTextureSize);
        if (resolvedResolution == 0)
        {
            OLO_CORE_ERROR("WindSystem::Update — GridResolution is 0, using minimum of 1");
            resolvedResolution = 1;
        }

        // Pack UBO data
        const bool enabled = settings.Enabled && s_Data.m_GenerateShader->IsValid();
        const auto oldGPU = s_Data.m_GPUData;
        auto& gpu = s_Data.m_GPUData;
        gpu.DirectionAndSpeed = glm::vec4(safeDir, settings.Speed);
        gpu.GustAndTurbulence = glm::vec4(settings.GustStrength, settings.GustFrequency,
                                          settings.TurbulenceIntensity, settings.TurbulenceScale);
        gpu.GridMinAndSize = glm::vec4(gridMin, settings.GridWorldSize);
        gpu.TimeAndFlags = glm::vec4(s_Data.m_AccumulatedTime,
                                     enabled ? 1.0f : 0.0f,
                                     static_cast<f32>(resolvedResolution),
                                     s_Data.m_PrevAccumulatedTime);

        s_Data.m_FoliageHistoryValid = s_Data.m_HasPreviousUpdate &&
                                       Math::BitwiseEqual(oldGPU.DirectionAndSpeed, gpu.DirectionAndSpeed) &&
                                       Math::BitwiseEqual(oldGPU.GustAndTurbulence, gpu.GustAndTurbulence) &&
                                       Math::BitwiseEqual(oldGPU.TimeAndFlags.y, gpu.TimeAndFlags.y);
        s_Data.m_HasPreviousUpdate = true;

        // Upload UBO
        s_Data.m_WindUBO->SetData(&gpu, WindUBOData::GetSize());

        if (!enabled)
        {
            return; // UBO uploaded with Enabled=0; consumers will skip sampling
        }

        // --- Dispatch compute shader to regenerate the wind field ---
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
        genParams.GridMin = gridMin;
        genParams.GridWorldSize = settings.GridWorldSize;
        genParams.GridResolution = static_cast<i32>(resolvedResolution);
        genParams.WindDirection = safeDir;
        genParams.WindSpeed = settings.Speed;
        genParams.GustStrength = settings.GustStrength;
        genParams.GustFrequency = settings.GustFrequency;
        genParams.TurbulenceIntensity = settings.TurbulenceIntensity;
        genParams.TurbulenceScale = settings.TurbulenceScale;
        genParams.Time = s_Data.m_AccumulatedTime;
        s_Data.m_GenerateUBO->SetData(&genParams, sizeof(genParams));
        s_Data.m_GenerateUBO->Bind();

        // Bind wind field as image for writing (unit 0, mip 0, layered for 3D)
        // Persistent: the wind field is a system-owned 3D texture that outlives every
        // frame, so its descriptor is memoised rather than re-minted each tick.
        HeapBinding::BindImageOrOffset(0, s_Data.m_WindField->GetRHIHandle(), 0, true, 0,
                                       RHI::Access::StorageWrite, RHI::Format::RGBA16Float,
                                       RHI::HeapSlotLifetime::Persistent);
        HeapBinding::FlushOffsets();

        // Dispatch: local_size(8,8,8) → ceil(resolution/8) groups per axis
        u32 groups = (resolvedResolution + 7) / 8;
        RenderCommand::DispatchCompute(groups, groups, groups);

        // Barrier: ensure all image stores complete before consumers sample
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderImageAccess | MemoryBarrierFlags::TextureFetch);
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

        if (!settings.Enabled)
        {
            return glm::vec3(0.0f);
        }

        glm::vec3 dir = NormalizeOrFallback(settings.Direction);
        f32 speed = settings.Speed;

        // Gust modulation: a sine front that travels downwind
        f32 gustPhase = time * settings.GustFrequency * 6.2831853f; // 2 * PI
        f32 spatialOffset = glm::dot(worldPos, dir) * 0.05f;
        f32 gust = 1.0f + settings.GustStrength * std::sin(gustPhase - spatialOffset);

        return dir * speed * gust;
    }
} // namespace OloEngine
