#pragma once

#include "OloEngine/Core/Base.h"

#include <limits>

namespace OloEngine
{
    // When a time-of-day sky takes its expensive bakes, and how the frame
    // blends between them (issue #1993).
    //
    // A sky bake (the cubemap plus its IBL convolution) costs milliseconds, so
    // it cannot follow the clock every frame. The old cadence baked at whole
    // steps of the rebake quantum and showed each bake until the next one,
    // which at a fast clock was a visible lighting step every half second.
    // This schedule keeps two keyframes, one at or behind the clock and one
    // ahead of it, and the frame shows the blend between them, so the light
    // changes continuously at any clock rate. When the clock passes a keyframe,
    // the passed one is dropped and a new one is baked a span further on.
    //
    // The span between keyframes is the authored minimum in game time, widened
    // so bakes come at most once per kMinRealSecondsBetweenBakes of real time at
    // the clock's measured rate: a faster clock blends across more game time
    // instead of baking more often. A jump that leaves the bracket (an editor
    // scrub, a loaded save, a year wrap) or a change to any other bake input
    // restarts the pair with one bake at the clock, which shows unblended.
    //
    // The light also follows what no clock foretells: the weather and the viewer's
    // height (issue #2190). Retarget turns what is shown into the earlier keyframe
    // and blends to a keyframe for the new weather over kDriftSeconds of real time,
    // whether the clock runs or stands.
    //
    // Time is continuous game hours: (day of year - 1) * 24 + hour of day.
    // Pure CPU state, pinned by SkyKeyframeScheduleTest.
    class SkyKeyframeSchedule
    {
      public:
        // The real-time floor between bakes while the clock runs.
        static constexpr f64 kMinRealSecondsBetweenBakes = 0.25;
        // How long the light takes to follow a change of weather or height.
        static constexpr f64 kDriftSeconds = 0.3;

        enum class Action : u8
        {
            Keep,           // no bake this frame
            Restart,        // bake once at BakeHours; it is both keyframes
            ExtendForward,  // the later keyframe becomes the earlier; bake the new later one at BakeHours
            ExtendBackward, // the earlier keyframe becomes the later; bake the new earlier one at BakeHours
            AdoptPrepared,  // the later keyframe becomes the earlier; the prepared one, at BakeHours, is the new later
            Settle          // a Retarget has run its course: the later keyframe is both keyframes
        };

        struct Step
        {
            Action What = Action::Keep;
            f64 BakeHours = 0.0;
        };

        // Once per rendered frame, before the frame's bake. `clockHours` is the
        // continuous game time, `realSeconds` a monotonic wall clock,
        // `minSpanHours` the authored minimum span between keyframes in game
        // hours, `inputsHash` a hash of every other bake input. Non-finite
        // inputs are treated as a restart at the last good time.
        //
        // `preparedHours` is a keyframe the caller baked ahead of time (NaN for
        // none, see NextKeyframeHours). When the clock passes the later
        // keyframe and the prepared one lies ahead of the clock within two
        // spans, it becomes the later keyframe (AdoptPrepared) and nothing has
        // to be baked this frame.
        [[nodiscard]] Step Update(f64 clockHours, f64 realSeconds, f64 minSpanHours, u64 inputsHash,
                                  f64 preparedHours = std::numeric_limits<f64>::quiet_NaN());

        // Where the keyframe after the later one will fall at the current rate:
        // what a caller prepares ahead of time.
        [[nodiscard]] f64 NextKeyframeHours(f64 minSpanHours) const
        {
            return m_LaterHours + SpanHours(minSpanHours);
        }

        // The caller has made what it shows now the earlier keyframe and has baked a
        // later one for `targetHours`, a little ahead of the clock (at the clock when
        // it stands). `realSeconds` is this frame's. Until the blend is over, no
        // keyframe is asked for; then Update answers Settle once.
        void Retarget(f64 targetHours, f64 realSeconds);
        [[nodiscard]] bool IsRetargeting() const
        {
            return m_Retargeting;
        }

        // How much of the later keyframe is shown, in [0, 1]: where the clock sits
        // between the two, or how far a Retarget has got. 0 with a single keyframe
        // (after a restart).
        [[nodiscard]] f32 BlendFactor() const;

        [[nodiscard]] f64 EarlierHours() const
        {
            return m_EarlierHours;
        }
        [[nodiscard]] f64 LaterHours() const
        {
            return m_LaterHours;
        }
        // The measured clock rate, in game hours per real second.
        [[nodiscard]] f64 RateHoursPerSecond() const
        {
            return m_RateHoursPerSecond;
        }
        // The span the next keyframe would be placed at.
        [[nodiscard]] f64 SpanHours(f64 minSpanHours) const;

        // Forget everything: the next Update restarts.
        void Reset();

      private:
        bool m_Valid = false;
        u64 m_InputsHash = 0;
        f64 m_EarlierHours = 0.0;
        f64 m_LaterHours = 0.0;
        f64 m_ClockHours = 0.0;

        bool m_HasSample = false;
        f64 m_LastClockHours = 0.0;
        f64 m_LastRealSeconds = 0.0;
        bool m_HasRate = false;
        bool m_LastSampleStill = false;
        f64 m_RateHoursPerSecond = 0.0;
        f64 m_FrameSeconds = 0.0;

        bool m_Retargeting = false;
        f64 m_RetargetStart = 0.0;
    };
} // namespace OloEngine
