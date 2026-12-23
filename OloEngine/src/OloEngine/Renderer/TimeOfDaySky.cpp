#include "OloEnginePCH.h"
#include "OloEngine/Renderer/TimeOfDaySky.h"
#include "OloEngine/Renderer/TimeOfDaySkyHolder.h"

#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/EnvironmentMap.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/ShaderLibrary.h"
#include "OloEngine/Renderer/TextureCubemap.h"
#include "OloEngine/Renderer/UniformBuffer.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace OloEngine
{
    namespace
    {
        // The ambient light starts a fade when the weather has moved it this many
        // noticeable steps from the keyframe it is heading for.
        constexpr f32 kWeatherFadeSteps = 1.0f;
        // More than this between two frames is no weather change but another weather (a
        // script, a loaded save, a transition of no length): show it at once.
        constexpr f32 kWeatherJumpSteps = 20.0f;

        [[nodiscard]] Ref<TextureCubemap> CreateSkyCubemap(u32 resolution)
        {
            CubemapSpecification spec;
            spec.Width = resolution;
            spec.Height = resolution;
            spec.Format = ImageFormat::RGBA32F;
            spec.GenerateMips = true;
            return TextureCubemap::Create(spec);
        }

        // The ambient maps match the keyframe bakes texel for texel: the default
        // IBLConfiguration AtmosphereSky::Generate bakes with.
        [[nodiscard]] Ref<TextureCubemap> CreateIrradianceCubemap()
        {
            const IBLConfiguration config;
            CubemapSpecification spec;
            spec.Width = config.IrradianceResolution;
            spec.Height = config.IrradianceResolution;
            spec.Format = ImageFormat::RGBA32F;
            spec.GenerateMips = false;
            return TextureCubemap::Create(spec);
        }

        [[nodiscard]] Ref<TextureCubemap> CreatePrefilterCubemap()
        {
            const IBLConfiguration config;
            CubemapSpecification spec;
            spec.Width = config.PrefilterResolution;
            spec.Height = config.PrefilterResolution;
            spec.Format = ImageFormat::RGBA32F;
            spec.GenerateMips = true;
            return TextureCubemap::Create(spec);
        }

        // The parts of the parameters that the weather and the viewer move, not the clock.
        void CopyWeather(const AtmosphereSkyParameters& from, AtmosphereSkyParameters& to)
        {
            to.Air = from.Air;
            to.CloudCover = from.CloudCover;
            to.CloudCoverage = from.CloudCoverage;
            to.CloudWetness = from.CloudWetness;
        }

        [[nodiscard]] bool SameWeather(const AtmosphereSkyParameters& a, const AtmosphereSkyParameters& b)
        {
            return Math::BitwiseEqual(a.Air.Haze, b.Air.Haze) && Math::BitwiseEqual(a.Air.HeightKm, b.Air.HeightKm) &&
                   Math::BitwiseEqual(a.Air.GroundBrightness, b.Air.GroundBrightness) && Math::BitwiseEqual(a.CloudCover, b.CloudCover) &&
                   Math::BitwiseEqual(a.CloudCoverage, b.CloudCoverage) && Math::BitwiseEqual(a.CloudWetness, b.CloudWetness);
        }
    } // namespace

    TimeOfDaySky::TimeOfDaySky() = default;
    TimeOfDaySky::~TimeOfDaySky() = default;

    void TimeOfDaySky::Reset()
    {
        m_Schedule.Reset();
        m_Earlier = {};
        m_Later = {};
        m_Next = {};
        m_HasLive = false;
        m_WeatherJumped = false;
        m_ShownSky.Reset();
        m_ShownIrradiance.Reset();
        m_ShownPrefilter.Reset();
        m_Presented.Reset();
        m_Plan.Abandon();
        m_PaintUnavailable = false;
        m_BlendUnavailable = false;
        m_FadeSteps = 0.0f;
        m_BlendedFactor = 0.0f;
        m_BlendedEarlier = nullptr;
        m_BlendedLater = nullptr;
        m_WeatherAskedHash = 0;
        m_WeatherLeft = false;
        m_BakeFailed = false;
        m_HasPreviousClock = false;
        m_HasPresentedFrame = false;
        m_PresentedEnvironment.Reset();
    }

    TimeOfDaySky::Keyframe TimeOfDaySky::Bake(const AtmosphereSkyParameters& parameters, const Frame& frame)
    {
        ++m_BakeCount;
        // Keyframes recur several times a second at a fast clock: no GPU wait
        // to time them, no info lines, and the BRDF table (which depends only
        // on the configuration) integrated once and shared.
        IBLConfiguration config;
        config.Recurring = true;
        config.SharedBRDFLut = m_BRDFLut;
        Keyframe keyframe;
        keyframe.Baked = AtmosphereSky::Generate(parameters, frame.Resolution, config);
        if (!keyframe.Baked)
        {
            m_BakeFailed = true;
            m_BakeFailedInputsHash = frame.InputsHash;
            OLO_CORE_ERROR("TimeOfDaySky: the keyframe bake failed (see above); the computed sky is not retried until its inputs change or Force Rebake");
            return keyframe;
        }
        keyframe.Look = AtmosphereSky::LookOf(AtmosphereSky::ComputeUBO(parameters, frame.Resolution));
        if (!m_BRDFLut)
            m_BRDFLut = keyframe.Baked->GetBRDFLutMap();
        return keyframe;
    }

    void TimeOfDaySky::ShowKeyframe(const Keyframe& keyframe)
    {
        m_Plan.Abandon();
        m_ShownSky = keyframe.Baked->GetEnvironmentMap();
        m_ShownLook = keyframe.Look;
        m_ShownIrradiance = keyframe.Baked->GetIrradianceMap();
        m_ShownPrefilter = keyframe.Baked->GetPrefilterMap();
        // That very bake, so a sky that stands still binds nothing of its own.
        m_Presented = keyframe.Baked;
        m_BlendedFactor = 0.0f;
        m_BlendedEarlier = keyframe.Baked.Raw();
        m_BlendedLater = keyframe.Baked.Raw();
    }

    bool TimeOfDaySky::EnsureTargets(u32 resolution)
    {
        if (m_TargetResolution == resolution)
            return true;
        if (m_PaintUnavailable && m_BlendUnavailable)
            return false; // said so already

        std::array<Ref<TextureCubemap>, 2> pictures{ CreateSkyCubemap(resolution), CreateSkyCubemap(resolution) };
        std::array<AmbientTarget, 2> ambient{ AmbientTarget{ CreateIrradianceCubemap(), CreatePrefilterCubemap() },
                                              AmbientTarget{ CreateIrradianceCubemap(), CreatePrefilterCubemap() } };
        if (!pictures[0] || !pictures[1] || !ambient[0].Irradiance || !ambient[0].Prefilter || !ambient[1].Irradiance || !ambient[1].Prefilter)
        {
            OLO_CORE_ERROR("TimeOfDaySky: failed to allocate the {0}x{0} sky targets; the sky stands still at its keyframe until Force Rebake",
                           resolution);
            m_PaintUnavailable = true;
            m_BlendUnavailable = true;
            return false;
        }
        m_Pictures = std::move(pictures);
        m_Ambient = std::move(ambient);
        m_HiddenPicture = 0;
        m_AmbientTarget = 0;
        m_TargetResolution = resolution;
        return true;
    }

    bool TimeOfDaySky::EnsureSkyBuffers()
    {
        if (!m_CameraUBO)
            m_CameraUBO = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA, "CameraMatrices", "Camera");
        if (!m_SkyUBO)
            m_SkyUBO = UniformBuffer::Create(sizeof(AtmosphereSkyUBO), ShaderBindingLayout::UBO_ATMOSPHERE_SKY);
        return m_CameraUBO && m_SkyUBO && Renderer3D::GetShaderLibrary().Exists("AtmosphereSky");
    }

    void TimeOfDaySky::UpdateLiveSky(const Frame& frame, const ParametersAt& parametersAt)
    {
        const AtmosphereSkyParameters now = parametersAt(frame.ClockHours);
        const u64 hash = AtmosphereSky::HashParameters(now, frame.Resolution);
        m_WeatherJumped = false;
        m_LivePerFrame = 0.0f;
        if (m_HasLive && hash == m_LiveHash)
            return;

        const AtmosphereSkyUBO sky = AtmosphereSky::ComputeUBO(now, frame.Resolution);
        const SkyLook look = AtmosphereSky::LookOf(sky);
        if (m_HasLive)
        {
            m_LivePerFrame = SkyDifference(m_LiveLook, look);
            if (!SameWeather(m_LiveParameters, now))
            {
                // This moment under the last frame's weather: what the weather alone did.
                AtmosphereSkyParameters before = now;
                CopyWeather(m_LiveParameters, before);
                m_WeatherJumped = SkyLightDifference(AtmosphereSky::LookOf(AtmosphereSky::ComputeUBO(before, frame.Resolution)), look) > kWeatherJumpSteps;
            }
        }
        m_LiveParameters = now;
        m_Live = sky;
        m_LiveLook = look;
        m_LiveHash = hash;
        m_HasLive = true;
    }

    Ref<EnvironmentMap> TimeOfDaySky::Present(const Frame& frame, const ParametersAt& parametersAt)
    {
        OLO_PROFILE_FUNCTION();
        // In the CPU scope table (olo_perf_cpu_scopes): every bake, paint and
        // blend of the computed sky runs inside this scope.
        OLO_PERF_SCOPE_AUTO("TimeOfDaySky::Present");

        // A second view of the same physical frame shows what the first did:
        // the schedule samples the clock once per frame, or the second view's
        // later wall time at the same clock would drag the measured rate down.
        if (m_HasPresentedFrame && frame.PhysicalFrame == m_PresentedFrame &&
            Math::BitwiseEqual(frame.ClockHours, m_PresentedClockHours))
            return m_PresentedEnvironment;

        UpdateLiveSky(frame, parametersAt);

        // A bake that failed for these very inputs is not retried every frame;
        // the frame keeps showing whatever did bake (null only when nothing has).
        if (m_BakeFailed && m_BakeFailedInputsHash == frame.InputsHash)
            return m_Presented;
        m_BakeFailed = false;

        const u64 bakesBefore = m_BakeCount;
        Ref<EnvironmentMap> presented = PresentFrame(frame, parametersAt);
        const bool clockRuns = m_HasPreviousClock && frame.ClockHours > m_PreviousClockHours;
        m_PreviousClockHours = frame.ClockHours;
        m_HasPreviousClock = std::isfinite(frame.ClockHours);
        // Never in a frame that already baked a keyframe whole.
        if (m_BakeCount == bakesBefore)
            AdvancePreparation(frame, parametersAt, clockRuns);
        m_HasPresentedFrame = true;
        m_PresentedFrame = frame.PhysicalFrame;
        m_PresentedClockHours = frame.ClockHours;
        m_PresentedEnvironment = presented;
        return presented;
    }

    bool TimeOfDaySky::WeatherLeftKeyframe(const Frame& frame, const ParametersAt& parametersAt)
    {
        const AtmosphereSkyParameters then = parametersAt(m_Schedule.LaterHours());
        const u64 hash = AtmosphereSky::HashParameters(then, frame.Resolution);
        if (hash != m_WeatherAskedHash)
        {
            m_WeatherAskedHash = hash;
            m_WeatherLeft = SkyLightDifference(m_Later.Look, AtmosphereSky::LookOf(AtmosphereSky::ComputeUBO(then, frame.Resolution))) >= kWeatherFadeSteps;
        }
        return m_WeatherLeft;
    }

    void TimeOfDaySky::AdvancePreparation(const Frame& frame, const ParametersAt& parametersAt, bool clockRuns)
    {
        // A first bake has made the BRDF table the prepared keyframe shares. A
        // weather keyframe that is ready is taken over by the next frame.
        if (!m_BRDFLut || !m_Later.Baked || (m_Next.Ready && m_Next.ForWeather))
            return;

        const f64 rate = clockRuns ? m_Schedule.RateHoursPerSecond() : 0.0;
        if (!m_Next.ForWeather && !m_Schedule.IsRetargeting())
        {
            // A clock that reaches its next keyframe within two fades brings the new
            // weather with it. One that has just passed its last (a fade settles there)
            // needs the keyframe that is ready in the next frame: to drop it now would
            // bake one whole.
            const bool clockIsSoonThere = rate > 0.0 && m_Schedule.LaterHours() - frame.ClockHours < rate * 2.0 * SkyKeyframeSchedule::kDriftSeconds;
            if (!clockIsSoonThere && WeatherLeftKeyframe(frame, parametersAt))
            {
                // A keyframe that waits for the clock to get there is for the old weather too.
                m_Next = {};
                m_Next.ForWeather = true;
            }
        }
        if (!m_Next.ForWeather && (m_Next.Ready || rate <= 0.0))
            return;

        ShaderLibrary& library = Renderer3D::GetShaderLibrary();
        if (m_Next.Stage == 0)
        {
            // A fade ends where the clock will be when it is over; three frames of
            // preparation come first.
            m_Next.Hours = m_Next.ForWeather ? frame.ClockHours + rate * (SkyKeyframeSchedule::kDriftSeconds + 0.05)
                                             : m_Schedule.NextKeyframeHours(frame.MinSpanHours);
            m_Next.InputsHash = frame.InputsHash;
            m_Next.Resolution = frame.Resolution;
            m_Next.Sky = CreateSkyCubemap(frame.Resolution);
            if (!m_Next.Sky || !EnsureSkyBuffers())
            {
                m_Next = {};
                return;
            }
            const AtmosphereSkyUBO sky = AtmosphereSky::ComputeUBO(parametersAt(m_Next.Hours), frame.Resolution);
            m_Next.Look = AtmosphereSky::LookOf(sky);
            m_SkyUBO->SetData(&sky, sizeof(AtmosphereSkyUBO));
            if (!SkyBake::RenderSkyToCubemap(m_Next.Sky, library.Get("AtmosphereSky"), m_CameraUBO, m_SkyUBO, m_SkyTargets))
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
            m_Next.Irradiance = CreateIrradianceCubemap();
            if (!m_Next.Irradiance)
            {
                m_Next = {};
                return;
            }
            IBLPrecompute::GenerateIrradianceMapAdvanced(m_Next.Sky, m_Next.Irradiance, library, config);
            m_Next.Stage = 2;
            return;
        }

        m_Next.Prefilter = CreatePrefilterCubemap();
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

    void TimeOfDaySky::AdoptWeatherKeyframe(const Frame& frame)
    {
        // What is shown now stays as it is and becomes the start of the fade; the
        // blend goes on into the other pair of maps. The shown maps are a mix of two
        // keyframes, so the way from them is at most the same mix of the ways from
        // each. Not the way from the shown picture: that has followed the weather
        // already, and measured from it there would be nothing left to fade.
        m_FadeSteps = glm::mix(SkyFadeSteps(m_Earlier.Look, m_Next.Look), SkyFadeSteps(m_Later.Look, m_Next.Look), m_BlendedFactor);
        if (m_BlendedFactor >= 0.5f)
            m_Earlier.Look = m_Later.Look;
        m_Earlier.Baked = EnvironmentMap::CreateFromTextures(m_ShownSky, m_ShownIrradiance, m_ShownPrefilter, m_BRDFLut);
        if (m_ShownIrradiance == m_Ambient[m_AmbientTarget].Irradiance)
            m_AmbientTarget ^= 1u;
        m_Later.Baked = m_Next.Ready;
        m_Later.Look = m_Next.Look;
        m_WeatherAskedHash = 0;
        m_Schedule.Retarget(m_Next.Hours, frame.RealSeconds);
        m_Next = {};
    }

    bool TimeOfDaySky::PaintPicture()
    {
        if (m_PaintUnavailable)
            return false;
        const SkyPaintPlan::Step step = m_Plan.Advance(SkyDifference(m_ShownLook, m_LiveLook), m_LivePerFrame);
        if (step.FaceCount == 0)
            return false;
        if (step.Starts)
        {
            m_PaintSky = m_Live;
            m_PaintLook = m_LiveLook;
        }
        const Ref<TextureCubemap>& picture = m_Pictures[m_HiddenPicture];
        bool painted = EnsureSkyBuffers();
        if (painted)
        {
            // In every frame: the buffer is shared with the keyframes' sky stage.
            m_SkyUBO->SetData(&m_PaintSky, sizeof(AtmosphereSkyUBO));
            painted = SkyBake::RenderSkyFaces(picture, Renderer3D::GetShaderLibrary().Get("AtmosphereSky"), m_CameraUBO, m_SkyUBO, m_SkyTargets,
                                              step.FirstFace, step.FaceCount, step.Completes);
        }
        if (!painted)
        {
            // Logged once: the next frames keep the last picture.
            m_PaintUnavailable = true;
            m_Plan.Abandon();
            OLO_CORE_ERROR("TimeOfDaySky: the sky cannot be painted (see above); it stands still until Force Rebake");
            return false;
        }
        m_PaintedFaceCount += step.FaceCount;
        if (step.Completes)
        {
            m_ShownSky = picture;
            m_ShownLook = m_PaintLook;
            m_HiddenPicture ^= 1u;
            ++m_PictureCount;
            Renderer3D::NoteEnvironmentContentChanged();
        }
        return true;
    }

    void TimeOfDaySky::BlendAmbient(bool alsoPainted)
    {
        const bool newKeyframes = m_BlendedEarlier != m_Earlier.Baked.Raw() || m_BlendedLater != m_Later.Baked.Raw();
        if (m_Earlier.Baked == m_Later.Baked)
        {
            if (newKeyframes)
            {
                m_ShownIrradiance = m_Later.Baked->GetIrradianceMap();
                m_ShownPrefilter = m_Later.Baked->GetPrefilterMap();
                m_BlendedFactor = 0.0f;
                m_BlendedEarlier = m_BlendedLater = m_Later.Baked.Raw();
                Renderer3D::NoteEnvironmentContentChanged();
            }
            return;
        }
        if (m_BlendUnavailable || !m_Earlier.Baked->HasIBL() || !m_Later.Baked->HasIBL())
            return;

        const f32 factor = m_Schedule.BlendFactor();
        const f32 behind = std::abs(factor - m_BlendedFactor) * m_FadeSteps;
        const bool arrived = factor >= 1.0f && m_BlendedFactor < 1.0f;
        // A frame that painted leaves the blend to the next one, unless it is late.
        if (!newKeyframes && !arrived && behind < (alsoPainted ? 2.0f : 1.0f))
            return;

        ShaderLibrary& library = Renderer3D::GetShaderLibrary();
        const AmbientTarget& target = m_Ambient[m_AmbientTarget];
        const bool blended = IBLPrecompute::BlendCubemaps(m_Earlier.Baked->GetIrradianceMap(), m_Later.Baked->GetIrradianceMap(), factor,
                                                          target.Irradiance, 1, library, m_IrradianceBlendTargets) &&
                             IBLPrecompute::BlendCubemaps(m_Earlier.Baked->GetPrefilterMap(), m_Later.Baked->GetPrefilterMap(), factor,
                                                          target.Prefilter, IBLPrecompute::PrefilterMipLevels, library, m_PrefilterBlendTargets);
        if (!blended)
        {
            m_BlendUnavailable = true;
            OLO_CORE_ERROR("TimeOfDaySky: the ambient light cannot be blended (see above); it stands still until Force Rebake");
            return;
        }
        m_ShownIrradiance = target.Irradiance;
        m_ShownPrefilter = target.Prefilter;
        m_BlendedFactor = factor;
        m_BlendedEarlier = m_Earlier.Baked.Raw();
        m_BlendedLater = m_Later.Baked.Raw();
        ++m_BlendCount;
        // Same handles, new content: tell the renderer, whose environment
        // record only sees handles (the path tracer's accumulation).
        Renderer3D::NoteEnvironmentContentChanged();
    }

    Ref<EnvironmentMap> TimeOfDaySky::PresentFrame(const Frame& frame, const ParametersAt& parametersAt)
    {
        if (m_WeatherJumped)
        {
            m_Schedule.Reset();
            m_Next = {};
        }

        // A keyframe prepared over earlier frames, if it is for these inputs.
        const bool preparedUsable = m_Next.Ready && !m_Next.ForWeather && m_Next.InputsHash == frame.InputsHash && m_Next.Resolution == frame.Resolution;
        const f64 preparedHours = preparedUsable ? m_Next.Hours : std::numeric_limits<f64>::quiet_NaN();
        const SkyKeyframeSchedule::Step step = m_Schedule.Update(frame.ClockHours, frame.RealSeconds, frame.MinSpanHours,
                                                                 frame.InputsHash, preparedHours);
        switch (step.What)
        {
            case SkyKeyframeSchedule::Action::Restart:
                m_Next = {};
                m_Earlier = Bake(parametersAt(step.BakeHours), frame);
                m_Later = m_Earlier;
                if (m_Later.Baked)
                    ShowKeyframe(m_Later);
                break;
            case SkyKeyframeSchedule::Action::ExtendForward:
                // The prepared keyframe (if any) was not ready or no longer fits.
                m_Next = {};
                m_Earlier = m_Later;
                m_Later = Bake(parametersAt(step.BakeHours), frame);
                break;
            case SkyKeyframeSchedule::Action::AdoptPrepared:
                m_Earlier = m_Later;
                m_Later = { m_Next.Ready, m_Next.Look };
                m_Next = {};
                break;
            case SkyKeyframeSchedule::Action::ExtendBackward:
                m_Next = {};
                m_Later = m_Earlier;
                m_Earlier = Bake(parametersAt(step.BakeHours), frame);
                break;
            case SkyKeyframeSchedule::Action::Settle:
                m_Earlier = m_Later;
                break;
            case SkyKeyframeSchedule::Action::Keep:
                if (m_Next.Ready && m_Next.ForWeather)
                {
                    if (m_Next.InputsHash == frame.InputsHash && m_Next.Resolution == frame.Resolution && EnsureTargets(frame.Resolution))
                        AdoptWeatherKeyframe(frame);
                    else
                        m_Next = {};
                }
                break;
        }
        if (step.What != SkyKeyframeSchedule::Action::Keep)
        {
            m_WeatherAskedHash = 0;
            m_FadeSteps = SkyFadeSteps(m_Earlier.Look, m_Later.Look);
        }

        // A failed bake (logged by the generator) leaves one side empty: show what
        // was shown.
        if (!m_Earlier.Baked || !m_Later.Baked)
            return m_Presented;

        const bool moved = SkyDifference(m_ShownLook, m_LiveLook) >= 1.0f || m_Earlier.Baked != m_Later.Baked;
        if (moved && !EnsureTargets(frame.Resolution))
            return m_Presented;
        const bool painted = PaintPicture();
        BlendAmbient(painted);

        if (m_Presented->GetEnvironmentMap() != m_ShownSky || m_Presented->GetIrradianceMap() != m_ShownIrradiance ||
            m_Presented->GetPrefilterMap() != m_ShownPrefilter)
            m_Presented = EnvironmentMap::CreateFromTextures(m_ShownSky, m_ShownIrradiance, m_ShownPrefilter, m_BRDFLut);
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
