#pragma once

#include "OloEngine/Atmosphere/SkyKeyframeSchedule.h"
#include "OloEngine/Atmosphere/SkyRepaint.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/AtmosphereSky.h"
#include "OloEngine/Renderer/IBLPrecompute.h"
#include "OloEngine/Renderer/SkyCubemapBake.h"

#include <array>
#include <functional>

namespace OloEngine
{
    class EnvironmentMap;
    class Texture2D;
    class TextureCubemap;
    class UniformBuffer;

    // The environment a computed sky presents each frame (issues #1993, #2190).
    //
    // Two things follow the clock, the weather and the viewer's height, each at
    // its own pace:
    //
    //  - The PICTURE (the cube map the camera, reflections and the path tracer
    //    see) is painted again only when the sky of now differs from it by a step
    //    an eye can just notice (SkyRepaint.h): into a second cube map, over as
    //    many frames as the change allows, then shown whole.
    //  - The AMBIENT LIGHT (irradiance and prefilter maps) needs a convolution
    //    that costs milliseconds. It is baked at the keyframes SkyKeyframeSchedule
    //    picks, one stage per frame ahead of time, and blended between the two
    //    around the clock. A change of weather or height fades to a keyframe of
    //    its own.
    //
    // A sky that does not change costs nothing: a paused clock and a scene without
    // one (one keyframe, restarted when an authored input changes) keep showing
    // their bake.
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
            // Every AUTHORED input other than the clock: a change shows at once, with a
            // whole bake. The weather and the viewer's height are not in it; they are
            // followed smoothly.
            u64 InputsHash = 0;
            u32 Resolution = 256;  // sky cubemap face size
            u64 PhysicalFrame = 0; // Renderer3D::GetPhysicalFrameSerial(): the views of one frame share a result
        };

        // The sky parameters at a continuous game hour, for the weather and the viewer of now.
        using ParametersAt = std::function<AtmosphereSkyParameters(f64 hours)>;

        // Bakes and paints what is due, then returns the environment map to bind
        // this frame. Null only when no bake has succeeded yet.
        [[nodiscard]] Ref<EnvironmentMap> Present(const Frame& frame, const ParametersAt& parametersAt);

        // The sky of this frame, exact: what the fog and the clouds take their light
        // from. Valid after the first Present.
        [[nodiscard]] const AtmosphereSkyUBO& GetLiveSky() const
        {
            return m_Live;
        }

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
        // Faces of the picture painted, keyframe bakes not counted, and pictures shown.
        [[nodiscard]] u64 GetPaintedFaceCount() const
        {
            return m_PaintedFaceCount;
        }
        [[nodiscard]] u64 GetPictureCount() const
        {
            return m_PictureCount;
        }
        // Frames that blended the ambient light anew.
        [[nodiscard]] u64 GetBlendCount() const
        {
            return m_BlendCount;
        }

      private:
        // One end of the ambient blend. `Look` is the sky the maps were baked from;
        // the picture shown meanwhile is newer (m_ShownLook).
        struct Keyframe
        {
            Ref<EnvironmentMap> Baked;
            SkyLook Look;
        };

        // The keyframe that will be needed next, baked one stage per frame: the sky,
        // the irradiance, the prefilter map. A whole bake is a few milliseconds of GPU
        // work at once, four times a second at a fast clock; split, it is a third of
        // that on three frames.
        struct Preparation
        {
            bool ForWeather = false; // it fades in as soon as it is ready, not when the clock gets there
            u32 Stage = 0;           // the next stage to run: 0 sky, 1 irradiance, 2 prefilter
            f64 Hours = 0.0;
            u64 InputsHash = 0;
            u32 Resolution = 0;
            SkyLook Look;
            Ref<TextureCubemap> Sky;
            Ref<TextureCubemap> Irradiance;
            Ref<TextureCubemap> Prefilter;
            Ref<EnvironmentMap> Ready; // set when all three stages ran
        };

        // A pair of maps the blend writes. Two of them, because a change of weather
        // turns the pair that is shown into the start of the next blend.
        struct AmbientTarget
        {
            Ref<TextureCubemap> Irradiance;
            Ref<TextureCubemap> Prefilter;
        };

        [[nodiscard]] Ref<EnvironmentMap> PresentFrame(const Frame& frame, const ParametersAt& parametersAt);
        void UpdateLiveSky(const Frame& frame, const ParametersAt& parametersAt);
        [[nodiscard]] Keyframe Bake(const AtmosphereSkyParameters& parameters, const Frame& frame);
        void ShowKeyframe(const Keyframe& keyframe);
        void AdvancePreparation(const Frame& frame, const ParametersAt& parametersAt, bool clockRuns);
        [[nodiscard]] bool WeatherLeftKeyframe(const Frame& frame, const ParametersAt& parametersAt);
        void AdoptWeatherKeyframe(const Frame& frame);
        [[nodiscard]] bool EnsureTargets(u32 resolution);
        [[nodiscard]] bool EnsureSkyBuffers();
        // True when it painted; a failure is logged once and stops the painting.
        bool PaintPicture();
        void BlendAmbient(bool alsoPainted);

        SkyKeyframeSchedule m_Schedule;
        Keyframe m_Earlier;
        Keyframe m_Later;
        Preparation m_Next;
        Ref<Texture2D> m_BRDFLut; // shared by every keyframe after the first

        // The sky of this frame.
        AtmosphereSkyParameters m_LiveParameters;
        AtmosphereSkyUBO m_Live{};
        SkyLook m_LiveLook;
        u64 m_LiveHash = 0;
        f32 m_LivePerFrame = 0.0f; // SkyDifference to the frame before
        bool m_HasLive = false;
        bool m_WeatherJumped = false;

        // What is shown now, and the environment that carries it.
        Ref<TextureCubemap> m_ShownSky;
        SkyLook m_ShownLook;
        Ref<TextureCubemap> m_ShownIrradiance;
        Ref<TextureCubemap> m_ShownPrefilter;
        Ref<EnvironmentMap> m_Presented;

        // Painting the next picture.
        SkyPaintPlan m_Plan;
        std::array<Ref<TextureCubemap>, 2> m_Pictures;
        u32 m_HiddenPicture = 0;
        AtmosphereSkyUBO m_PaintSky{};
        SkyLook m_PaintLook;
        Ref<UniformBuffer> m_CameraUBO;
        Ref<UniformBuffer> m_SkyUBO;
        SkyBake::RenderTargets m_SkyTargets;
        bool m_PaintUnavailable = false;

        // Blending the ambient light.
        std::array<AmbientTarget, 2> m_Ambient;
        u32 m_AmbientTarget = 0;
        // One per map: their mip sizes differ, so one cache would recreate its
        // framebuffers on every blend.
        IBLPrecompute::CubemapBlendTargets m_IrradianceBlendTargets;
        IBLPrecompute::CubemapBlendTargets m_PrefilterBlendTargets;
        f32 m_FadeSteps = 0.0f; // noticeable steps on the whole way from m_Earlier to m_Later
        f32 m_BlendedFactor = 0.0f;
        const EnvironmentMap* m_BlendedEarlier = nullptr;
        const EnvironmentMap* m_BlendedLater = nullptr;
        bool m_BlendUnavailable = false;
        u32 m_TargetResolution = 0;

        // The last answer of WeatherLeftKeyframe, for the parameters it was asked with.
        u64 m_WeatherAskedHash = 0;
        bool m_WeatherLeft = false;

        // A keyframe bake that failed for these inputs is not retried until
        // they change or Reset (the generator logs why, once).
        bool m_BakeFailed = false;
        u64 m_BakeFailedInputsHash = 0;

        // The clock of the previous frame, and the result of this physical frame for
        // its further views.
        bool m_HasPreviousClock = false;
        f64 m_PreviousClockHours = 0.0;
        bool m_HasPresentedFrame = false;
        u64 m_PresentedFrame = 0;
        f64 m_PresentedClockHours = 0.0;
        Ref<EnvironmentMap> m_PresentedEnvironment;

        u64 m_BakeCount = 0;
        u64 m_PreparedCount = 0;
        u64 m_BlendCount = 0;
        u64 m_PaintedFaceCount = 0;
        u64 m_PictureCount = 0;
    };
} // namespace OloEngine
