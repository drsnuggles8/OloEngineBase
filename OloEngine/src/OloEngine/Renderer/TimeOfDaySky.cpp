#include "OloEnginePCH.h"
#include "OloEngine/Renderer/TimeOfDaySky.h"
#include "OloEngine/Renderer/TimeOfDaySkyHolder.h"

#include "OloEngine/Renderer/EnvironmentMap.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/ShaderLibrary.h"
#include "OloEngine/Renderer/TextureCubemap.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Core/PerformanceProfiler.h"

#include <cmath>
#include <limits>

namespace OloEngine
{
    TimeOfDaySky::TimeOfDaySky() = default;
    TimeOfDaySky::~TimeOfDaySky() = default;

    Ref<EnvironmentMap> TimeOfDaySky::Bake(const AtmosphereSkyParameters& parameters, u32 resolution, u64 inputsHash)
    {
        ++m_BakeCount;
        // Keyframes recur several times a second at a fast clock: no GPU wait
        // to time them, no info lines, and the BRDF table (which depends only
        // on the configuration) integrated once and shared.
        IBLConfiguration config;
        config.Recurring = true;
        config.SharedBRDFLut = m_BRDFLut;
        Ref<EnvironmentMap> baked = AtmosphereSky::Generate(parameters, resolution, config);
        if (!baked)
        {
            m_BakeFailed = true;
            m_BakeFailedInputsHash = inputsHash;
            OLO_CORE_ERROR("TimeOfDaySky: the keyframe bake failed (see above); the time-of-day sky is not retried until its inputs change or Force Rebake");
            return nullptr;
        }
        if (!m_BRDFLut)
            m_BRDFLut = baked->GetBRDFLutMap();
        return baked;
    }

    void TimeOfDaySky::Reset()
    {
        m_Next = {};
        m_HasPresentedFrame = false;
        m_PresentedEnvironment.Reset();
        m_BlendUnavailable = false;
        m_BakeFailed = false;
        m_HasPreviousClock = false;
        m_Schedule.Reset();
        m_Earlier.Reset();
        m_Later.Reset();
        m_LiveSkyHash = 0;
        m_BlendedFactor = -1.0f;
        m_BlendedEarlier = nullptr;
        m_BlendedLater = nullptr;
    }

    bool TimeOfDaySky::EnsureTargets(u32 resolution)
    {
        if (m_Sky && m_Irradiance && m_Prefilter && m_TargetResolution == resolution)
            return true;

        // The blend targets match the keyframe bakes texel for texel: the sky
        // cubemap as AtmosphereSky::Generate makes it, the IBL maps as the
        // default IBLConfiguration it bakes with does.
        const IBLConfiguration config;
        CubemapSpecification skySpec;
        skySpec.Width = resolution;
        skySpec.Height = resolution;
        skySpec.Format = ImageFormat::RGBA32F;
        skySpec.GenerateMips = true;
        CubemapSpecification irradianceSpec;
        irradianceSpec.Width = config.IrradianceResolution;
        irradianceSpec.Height = config.IrradianceResolution;
        irradianceSpec.Format = ImageFormat::RGBA32F;
        irradianceSpec.GenerateMips = false;
        CubemapSpecification prefilterSpec;
        prefilterSpec.Width = config.PrefilterResolution;
        prefilterSpec.Height = config.PrefilterResolution;
        prefilterSpec.Format = ImageFormat::RGBA32F;
        prefilterSpec.GenerateMips = true;

        m_Sky = TextureCubemap::Create(skySpec);
        m_Irradiance = TextureCubemap::Create(irradianceSpec);
        m_Prefilter = TextureCubemap::Create(prefilterSpec);
        m_Presented.Reset();
        m_LiveSkyHash = 0;
        m_BlendedFactor = -1.0f;
        if (!m_Sky || !m_Irradiance || !m_Prefilter)
        {
            OLO_CORE_ERROR("TimeOfDaySky: failed to allocate the {}x{} blend targets; the sky shows its keyframe bakes unblended",
                           resolution, resolution);
            m_Sky.Reset();
            m_Irradiance.Reset();
            m_Prefilter.Reset();
            m_TargetResolution = 0;
            return false;
        }
        m_TargetResolution = resolution;
        return true;
    }

    bool TimeOfDaySky::RenderLiveSky(const AtmosphereSkyParameters& parameters)
    {
        ShaderLibrary& library = Renderer3D::GetShaderLibrary();
        if (!library.Exists("AtmosphereSky"))
            return false;
        if (!m_SkyCameraUBO)
        {
            m_SkyCameraUBO = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(),
                                                   ShaderBindingLayout::UBO_CAMERA, "CameraMatrices", "Camera");
        }
        if (!m_SkyUBO)
            m_SkyUBO = UniformBuffer::Create(sizeof(AtmosphereSkyUBO), ShaderBindingLayout::UBO_ATMOSPHERE_SKY);
        if (!m_SkyCameraUBO || !m_SkyUBO)
            return false;
        const AtmosphereSkyUBO ubo = AtmosphereSky::ComputeUBO(parameters);
        m_SkyUBO->SetData(&ubo, sizeof(AtmosphereSkyUBO));
        return SkyBake::RenderSkyToCubemap(m_Sky, library.Get("AtmosphereSky"), m_SkyCameraUBO, m_SkyUBO, m_SkyTargets);
    }

    Ref<EnvironmentMap> TimeOfDaySky::Present(const Frame& frame, const ParametersAt& parametersAt)
    {
        OLO_PROFILE_FUNCTION();
        // In the CPU scope table (olo_perf_cpu_scopes): every bake and blend
        // of the time-of-day sky runs inside this scope.
        OLO_PERF_SCOPE_AUTO("TimeOfDaySky::Present");

        // A second view of the same physical frame shows what the first did:
        // the schedule samples the clock once per frame, or the second view's
        // later wall time at the same clock would drag the measured rate down.
        if (m_HasPresentedFrame && frame.PhysicalFrame == m_PresentedFrame &&
            Math::BitwiseEqual(frame.ClockHours, m_PresentedClockHours))
            return m_PresentedEnvironment;

        // A bake that failed for these very inputs is not retried every frame;
        // the frame keeps showing whatever keyframe did bake (null only when
        // none ever has).
        if (m_BakeFailed && m_BakeFailedInputsHash == frame.InputsHash)
            return m_Earlier ? m_Earlier : m_Later;
        m_BakeFailed = false;

        const u64 bakesBefore = m_BakeCount;
        Ref<EnvironmentMap> presented = PresentFrame(frame, parametersAt);
        const bool movedForward = m_HasPreviousClock && frame.ClockHours > m_PreviousClockHours;
        m_PreviousClockHours = frame.ClockHours;
        m_HasPreviousClock = std::isfinite(frame.ClockHours);
        if (movedForward)
            AdvancePreparation(frame, parametersAt, m_BakeCount != bakesBefore);
        m_HasPresentedFrame = true;
        m_PresentedFrame = frame.PhysicalFrame;
        m_PresentedClockHours = frame.ClockHours;
        m_PresentedEnvironment = presented;
        return presented;
    }

    void TimeOfDaySky::AdvancePreparation(const Frame& frame, const ParametersAt& parametersAt, bool bakedThisFrame)
    {
        // Only while the clock runs forward (the caller checks), never in a
        // frame that already baked a keyframe whole, and once a first bake has
        // made the BRDF table the prepared keyframe shares.
        if (bakedThisFrame || m_Next.Ready || !m_BRDFLut || !m_Later || m_Schedule.RateHoursPerSecond() <= 0.0)
            return;

        ShaderLibrary& library = Renderer3D::GetShaderLibrary();
        if (m_Next.Stage == 0)
        {
            m_Next.Hours = m_Schedule.NextKeyframeHours(frame.MinSpanHours);
            m_Next.InputsHash = frame.InputsHash;
            m_Next.Resolution = frame.Resolution;
            CubemapSpecification skySpec;
            skySpec.Width = frame.Resolution;
            skySpec.Height = frame.Resolution;
            skySpec.Format = ImageFormat::RGBA32F;
            skySpec.GenerateMips = true;
            m_Next.Sky = TextureCubemap::Create(skySpec);
            if (!library.Exists("AtmosphereSky") || !m_Next.Sky)
            {
                m_Next = {};
                return;
            }
            if (!m_NextCameraUBO)
                m_NextCameraUBO = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA, "CameraMatrices", "Camera");
            if (!m_NextSkyUBO)
                m_NextSkyUBO = UniformBuffer::Create(sizeof(AtmosphereSkyUBO), ShaderBindingLayout::UBO_ATMOSPHERE_SKY);
            if (!m_NextCameraUBO || !m_NextSkyUBO)
            {
                m_Next = {};
                return;
            }
            const AtmosphereSkyUBO ubo = AtmosphereSky::ComputeUBO(parametersAt(m_Next.Hours));
            m_NextSkyUBO->SetData(&ubo, sizeof(AtmosphereSkyUBO));
            if (!SkyBake::RenderSkyToCubemap(m_Next.Sky, library.Get("AtmosphereSky"), m_NextCameraUBO, m_NextSkyUBO, m_NextSkyTargets))
            {
                m_Next = {};
                return;
            }
            m_Next.Stage = 1;
            return;
        }

        IBLConfiguration config;
        config.Recurring = true;
        if (m_Next.Stage == 1)
        {
            CubemapSpecification irradianceSpec;
            irradianceSpec.Width = config.IrradianceResolution;
            irradianceSpec.Height = config.IrradianceResolution;
            irradianceSpec.Format = ImageFormat::RGBA32F;
            irradianceSpec.GenerateMips = false;
            m_Next.Irradiance = TextureCubemap::Create(irradianceSpec);
            if (!m_Next.Irradiance)
            {
                m_Next = {};
                return;
            }
            IBLPrecompute::GenerateIrradianceMapAdvanced(m_Next.Sky, m_Next.Irradiance, library, config);
            m_Next.Stage = 2;
            return;
        }

        CubemapSpecification prefilterSpec;
        prefilterSpec.Width = config.PrefilterResolution;
        prefilterSpec.Height = config.PrefilterResolution;
        prefilterSpec.Format = ImageFormat::RGBA32F;
        prefilterSpec.GenerateMips = true;
        m_Next.Prefilter = TextureCubemap::Create(prefilterSpec);
        if (!m_Next.Prefilter)
        {
            m_Next = {};
            return;
        }
        IBLPrecompute::GeneratePrefilterMapAdvanced(m_Next.Sky, m_Next.Prefilter, library, config);
        m_Next.Ready = EnvironmentMap::CreateFromTextures(m_Next.Sky, m_Next.Irradiance, m_Next.Prefilter, m_BRDFLut);
        ++m_BakeCount;
        ++m_PreparedCount;
    }

    Ref<EnvironmentMap> TimeOfDaySky::PresentFrame(const Frame& frame, const ParametersAt& parametersAt)
    {
        // A keyframe prepared over earlier frames, if it is for these inputs.
        const bool preparedUsable = m_Next.Ready && m_Next.InputsHash == frame.InputsHash && m_Next.Resolution == frame.Resolution;
        const f64 preparedHours = preparedUsable ? m_Next.Hours : std::numeric_limits<f64>::quiet_NaN();
        const SkyKeyframeSchedule::Step step = m_Schedule.Update(frame.ClockHours, frame.RealSeconds, frame.MinSpanHours,
                                                                 frame.InputsHash, preparedHours);
        switch (step.What)
        {
            case SkyKeyframeSchedule::Action::Restart:
                m_Next = {};
                m_Earlier = Bake(parametersAt(step.BakeHours), frame.Resolution, frame.InputsHash);
                m_Later = m_Earlier;
                break;
            case SkyKeyframeSchedule::Action::ExtendForward:
                // The prepared keyframe (if any) was not ready or no longer fits.
                m_Next = {};
                m_Earlier = m_Later;
                m_Later = Bake(parametersAt(step.BakeHours), frame.Resolution, frame.InputsHash);
                break;
            case SkyKeyframeSchedule::Action::AdoptPrepared:
                m_Earlier = m_Later;
                m_Later = m_Next.Ready;
                m_Next = {};
                break;
            case SkyKeyframeSchedule::Action::ExtendBackward:
                m_Next = {};
                m_Later = m_Earlier;
                m_Earlier = Bake(parametersAt(step.BakeHours), frame.Resolution, frame.InputsHash);
                break;
            case SkyKeyframeSchedule::Action::Keep:
                break;
        }

        // A failed bake (logged by the generator) leaves one side empty until the
        // schedule's next keyframe retries: show what exists, unblended.
        if (!m_Earlier || !m_Later)
            return m_Earlier ? m_Earlier : m_Later;

        // On a keyframe, that bake is exactly the sky of this time.
        if (Math::BitwiseEqual(frame.ClockHours, m_Schedule.EarlierHours()))
            return m_Earlier;
        if (Math::BitwiseEqual(frame.ClockHours, m_Schedule.LaterHours()))
            return m_Later;

        if (!m_Earlier->HasIBL() || !m_Later->HasIBL() || !EnsureTargets(frame.Resolution))
            return m_Later;

        bool changed = false;
        const AtmosphereSkyParameters live = parametersAt(frame.ClockHours);
        const u64 liveHash = AtmosphereSky::HashParameters(live, frame.Resolution);
        if (liveHash != m_LiveSkyHash)
        {
            if (!RenderLiveSky(live))
                return m_Later;
            m_LiveSkyHash = liveHash;
            changed = true;
        }

        const f32 factor = m_Schedule.BlendFactor();
        if (m_BlendUnavailable)
            return m_Later;
        if (!Math::BitwiseEqual(factor, m_BlendedFactor) || m_BlendedEarlier != m_Earlier.Raw() || m_BlendedLater != m_Later.Raw())
        {
            ShaderLibrary& library = Renderer3D::GetShaderLibrary();
            const bool irradiance = IBLPrecompute::BlendCubemaps(m_Earlier->GetIrradianceMap(), m_Later->GetIrradianceMap(), factor,
                                                                 m_Irradiance, 1, library, m_IrradianceBlendTargets);
            const bool prefilter = irradiance &&
                                   IBLPrecompute::BlendCubemaps(m_Earlier->GetPrefilterMap(), m_Later->GetPrefilterMap(), factor,
                                                                m_Prefilter, IBLPrecompute::PrefilterMipLevels, library, m_PrefilterBlendTargets);
            if (!irradiance || !prefilter)
            {
                // Logged once by BlendCubemaps; the keyframes show unblended,
                // stepping as before, until Reset.
                m_BlendUnavailable = true;
                OLO_CORE_ERROR("TimeOfDaySky: the IBL blend is unavailable; the sky shows its keyframes unblended until Force Rebake");
                return m_Later;
            }
            m_BlendedFactor = factor;
            m_BlendedEarlier = m_Earlier.Raw();
            m_BlendedLater = m_Later.Raw();
            changed = true;
        }
        if (changed)
        {
            ++m_BlendCount;
            // Same handles, new content: tell the renderer, whose environment
            // record only sees handles (the path tracer's accumulation).
            Renderer3D::NoteEnvironmentContentChanged();
        }

        // The BRDF table depends only on the IBL configuration, which every
        // keyframe shares; take the later keyframe's.
        if (!m_Presented || m_Presented->GetBRDFLutMap() != m_Later->GetBRDFLutMap())
            m_Presented = EnvironmentMap::CreateFromTextures(m_Sky, m_Irradiance, m_Prefilter, m_Later->GetBRDFLutMap());
        return m_Presented;
    }

    TimeOfDaySkyHolder::TimeOfDaySkyHolder() = default;
    TimeOfDaySkyHolder::TimeOfDaySkyHolder(const TimeOfDaySkyHolder& /*other*/) {}
    TimeOfDaySkyHolder::TimeOfDaySkyHolder(TimeOfDaySkyHolder&& other) noexcept = default;
    TimeOfDaySkyHolder& TimeOfDaySkyHolder::operator=(const TimeOfDaySkyHolder& /*other*/)
    {
        return *this;
    }
    TimeOfDaySkyHolder& TimeOfDaySkyHolder::operator=(TimeOfDaySkyHolder&& other) noexcept = default;
    TimeOfDaySkyHolder::~TimeOfDaySkyHolder() = default;

    TimeOfDaySky& TimeOfDaySkyHolder::Get()
    {
        if (!m_State)
            m_State = Ref<TimeOfDaySky>::Create();
        return *m_State;
    }

    const TimeOfDaySky* TimeOfDaySkyHolder::Find() const
    {
        return m_State.Raw();
    }

    void TimeOfDaySkyHolder::Release()
    {
        m_State.Reset();
    }
} // namespace OloEngine
