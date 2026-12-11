#pragma once

#include "OloEngine/Atmosphere/SkyKeyframeSchedule.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/AtmosphereSky.h"
#include "OloEngine/Renderer/IBLPrecompute.h"
#include "OloEngine/Renderer/SkyCubemapBake.h"

#include <functional>

namespace OloEngine
{
    class EnvironmentMap;
    class Texture2D;
    class TextureCubemap;
    class UniformBuffer;

    // The environment a time-of-day sky presents each frame (issue #1993).
    //
    // The sky the camera sees is re-rendered from the analytic AtmosphereSky
    // shader at the clock's own time whenever the clock moves: that is six
    // small faces, so the sun, moon and stars move continuously and never
    // ghost. The irradiance and prefilter maps need a convolution that costs
    // milliseconds, so they are baked at the keyframes SkyKeyframeSchedule
    // picks and blended on the GPU between the two around the clock.
    //
    // Exactly on a keyframe (the first frame, a paused clock that has not moved
    // since its restart) the keyframe's own bake is presented unchanged, which
    // is what the old quantized bake showed at the same time.
    class TimeOfDaySky : public RefCounted
    {
      public:
        TimeOfDaySky();
        ~TimeOfDaySky() override;

        struct Frame
        {
            f64 ClockHours = 0.0;   // continuous game hours: (day of year - 1) * 24 + hour
            f64 RealSeconds = 0.0;  // monotonic wall clock
            f64 MinSpanHours = 0.0; // the authored rebake quantum, in game hours
            u64 InputsHash = 0;     // every bake input other than the clock
            u32 Resolution = 256;   // sky cubemap face size
            u64 PhysicalFrame = 0;  // Renderer3D::GetPhysicalFrameSerial(): the views of one frame share a result
        };

        // The sky parameters at a continuous game hour.
        using ParametersAt = std::function<AtmosphereSkyParameters(f64 hours)>;

        // Bakes what the schedule asks for, then returns the environment map to
        // bind this frame. Null only when no bake has succeeded yet.
        [[nodiscard]] Ref<EnvironmentMap> Present(const Frame& frame, const ParametersAt& parametersAt);

        // Forget the keyframes: the next Present restarts with one bake.
        void Reset();

        [[nodiscard]] const SkyKeyframeSchedule& GetSchedule() const
        {
            return m_Schedule;
        }
        // Keyframe bakes taken since construction (diagnostics and tests).
        [[nodiscard]] u64 GetBakeCount() const
        {
            return m_BakeCount;
        }
        // Keyframes prepared ahead over several frames rather than baked whole
        // in the frame that needed them (a subset of GetBakeCount).
        [[nodiscard]] u64 GetPreparedCount() const
        {
            return m_PreparedCount;
        }
        // Frames that re-rendered the live sky or re-blended the IBL.
        [[nodiscard]] u64 GetBlendCount() const
        {
            return m_BlendCount;
        }

      private:
        [[nodiscard]] Ref<EnvironmentMap> Bake(const AtmosphereSkyParameters& parameters, u32 resolution, u64 inputsHash);
        [[nodiscard]] Ref<EnvironmentMap> PresentFrame(const Frame& frame, const ParametersAt& parametersAt);
        // One stage of the next keyframe per frame while the clock runs: the
        // sky, then the irradiance, then the prefilter map. A whole bake in one
        // frame is a few milliseconds of GPU work at once, four times a second
        // at a fast clock; split, it is a third of that on three frames.
        void AdvancePreparation(const Frame& frame, const ParametersAt& parametersAt, bool bakedThisFrame);
        [[nodiscard]] bool EnsureTargets(u32 resolution);
        [[nodiscard]] bool RenderLiveSky(const AtmosphereSkyParameters& parameters);

        SkyKeyframeSchedule m_Schedule;
        Ref<EnvironmentMap> m_Earlier;
        Ref<EnvironmentMap> m_Later;
        Ref<Texture2D> m_BRDFLut; // shared by every keyframe after the first

        // What the blend writes, owned here so the handles the frame binds stay
        // stable while the clock runs.
        Ref<TextureCubemap> m_Sky;
        Ref<TextureCubemap> m_Irradiance;
        Ref<TextureCubemap> m_Prefilter;
        Ref<EnvironmentMap> m_Presented;
        u32 m_TargetResolution = 0;

        Ref<UniformBuffer> m_SkyCameraUBO;
        Ref<UniformBuffer> m_SkyUBO;
        SkyBake::RenderTargets m_SkyTargets;
        // One per target: their mip sizes differ, so one cache would recreate
        // its framebuffers on every blend.
        IBLPrecompute::CubemapBlendTargets m_IrradianceBlendTargets;
        IBLPrecompute::CubemapBlendTargets m_PrefilterBlendTargets;
        // A blend that failed (its shader or a framebuffer missing) is not
        // retried, nor its error logged again, until Reset.
        bool m_BlendUnavailable = false;
        // A keyframe bake that failed for these inputs is not retried until
        // they change or Reset (the generator logs why, once).
        bool m_BakeFailed = false;
        u64 m_BakeFailedInputsHash = 0;
        // The clock of the previous frame: keyframes are prepared only while
        // it runs forward.
        f64 m_PreviousClockHours = 0.0;
        // The result of this physical frame, for its further views.
        bool m_HasPresentedFrame = false;
        u64 m_PresentedFrame = 0;
        f64 m_PresentedClockHours = 0.0;
        Ref<EnvironmentMap> m_PresentedEnvironment;
        bool m_HasPreviousClock = false;

        // What the targets hold, so an unmoved clock re-renders nothing.
        u64 m_LiveSkyHash = 0;
        f32 m_BlendedFactor = -1.0f;
        const EnvironmentMap* m_BlendedEarlier = nullptr;
        const EnvironmentMap* m_BlendedLater = nullptr;

        // The keyframe after the later one, prepared ahead (AdvancePreparation).
        struct Preparation
        {
            u32 Stage = 0; // the next stage to run: 0 sky, 1 irradiance, 2 prefilter
            f64 Hours = 0.0;
            u64 InputsHash = 0;
            u32 Resolution = 0;
            Ref<TextureCubemap> Sky;
            Ref<TextureCubemap> Irradiance;
            Ref<TextureCubemap> Prefilter;
            Ref<EnvironmentMap> Ready; // set when all three stages ran
        };
        Preparation m_Next;
        Ref<UniformBuffer> m_NextCameraUBO;
        Ref<UniformBuffer> m_NextSkyUBO;
        SkyBake::RenderTargets m_NextSkyTargets;

        u64 m_BakeCount = 0;
        u64 m_PreparedCount = 0;
        u64 m_BlendCount = 0;
    };
} // namespace OloEngine
