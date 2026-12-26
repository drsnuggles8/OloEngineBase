#include "OloEnginePCH.h"
#include "OloEngine/Atmosphere/SkyKeyframeSchedule.h"
#include "OloEngine/Math/Math.h"

#include <algorithm>
#include <cmath>

namespace OloEngine
{
    namespace
    {
        // Smoothing of the measured clock rate and frame time: a quarter of each
        // new sample, so one long frame does not swing the span.
        constexpr f64 kRateSmoothing = 0.25;
        // A frame longer than this (a stall, a breakpoint, a load) says nothing
        // about the clock's rate and is left out of the estimate.
        constexpr f64 kMaxSampleSeconds = 2.0;
        // A frame that moves the clock further than this is a jump (an editor
        // scrub, a load), not a rate: speed 5 at 4 frames per second moves 1.5
        // game hours a frame. It restarts the keyframes and stays out of the
        // estimate, which would otherwise widen the span to a day.
        constexpr f64 kMaxSampleHours = 3.0;
        // The widest span: past a game day per keyframe the blend no longer
        // describes one day's light, and a clock that fast strobes anyway.
        constexpr f64 kMaxSpanHours = 24.0;
        // The authored minimum when it is missing or nonsense: the engine's
        // default rebake quantum, five game minutes.
        constexpr f64 kDefaultMinSpanHours = 5.0 / 60.0;
    } // namespace

    f64 SkyKeyframeSchedule::SpanHours(f64 minSpanHours) const
    {
        const f64 floorSpan = std::isfinite(minSpanHours) && minSpanHours > 0.0 ? minSpanHours : kDefaultMinSpanHours;
        // Four frames at least: a slow frame rate must not step past a keyframe
        // in one frame (a restart every frame), and the next keyframe is
        // prepared over three frames after the one that needed it.
        const f64 realSeconds = std::max(kMinRealSecondsBetweenBakes, 4.0 * m_FrameSeconds);
        return std::clamp(m_RateHoursPerSecond * realSeconds, floorSpan, std::max(floorSpan, kMaxSpanHours));
    }

    SkyKeyframeSchedule::Step SkyKeyframeSchedule::Update(f64 clockHours, f64 realSeconds, f64 minSpanHours, u64 inputsHash,
                                                          f64 preparedHours)
    {
        if (!std::isfinite(clockHours))
            clockHours = m_Valid ? m_ClockHours : 0.0;

        if (std::isfinite(realSeconds))
        {
            if (m_HasSample)
            {
                const f64 dt = realSeconds - m_LastRealSeconds;
                const f64 moved = std::abs(clockHours - m_LastClockHours);
                // A clock seen still that suddenly moves more than the span was
                // set (an inspector edit), not started: a jump, not a rate.
                const bool edited = m_LastSampleStill && moved > SpanHours(minSpanHours);
                if (dt > 0.0)
                    m_LastSampleStill = moved <= 0.0;
                if (dt > 0.0 && dt <= kMaxSampleSeconds && moved <= kMaxSampleHours && !edited)
                {
                    const f64 rate = moved / dt;
                    if (m_HasRate)
                    {
                        m_RateHoursPerSecond += kRateSmoothing * (rate - m_RateHoursPerSecond);
                        m_FrameSeconds += kRateSmoothing * (dt - m_FrameSeconds);
                    }
                    else
                    {
                        // The first sample is the estimate: smoothing up from
                        // zero would keep the span at its minimum for several
                        // frames and restart (bake) on each of them.
                        m_RateHoursPerSecond = rate;
                        m_FrameSeconds = dt;
                        m_HasRate = true;
                    }
                }
            }
            // A sample spans real time: a wall clock that did not move keeps
            // the last sample, so the next one measures the clock's whole move
            // over the whole time. One that went backwards starts anew here.
            if (!m_HasSample || !Math::BitwiseEqual(realSeconds, m_LastRealSeconds))
            {
                m_HasSample = true;
                m_LastClockHours = clockHours;
                m_LastRealSeconds = realSeconds;
            }
        }

        m_ClockHours = clockHours;
        const f64 span = SpanHours(minSpanHours);

        const bool restart = !m_Valid || inputsHash != m_InputsHash ||
                             clockHours < m_EarlierHours - span || clockHours > m_LaterHours + span;
        if (restart)
        {
            m_Valid = true;
            m_InputsHash = inputsHash;
            m_EarlierHours = clockHours;
            m_LaterHours = clockHours;
            m_Retargeting = false;
            return { Action::Restart, clockHours };
        }
        if (m_Retargeting)
        {
            // A wall clock that was set back starts the blend anew, or it would hang.
            m_RetargetStart = std::min(m_RetargetStart, m_LastRealSeconds);
            if (BlendFactor() < 1.0f)
                return {};
            m_Retargeting = false;
            // The keyframe was baked for where the clock was expected now. It stands
            // for where the clock is: a hair behind it would ask for a keyframe back in time.
            m_EarlierHours = clockHours;
            m_LaterHours = clockHours;
            return { Action::Settle, clockHours };
        }
        if (clockHours > m_LaterHours)
        {
            if (std::isfinite(preparedHours) && preparedHours > clockHours && preparedHours <= clockHours + 2.0 * span)
            {
                m_EarlierHours = m_LaterHours;
                m_LaterHours = preparedHours;
                return { Action::AdoptPrepared, preparedHours };
            }
            m_EarlierHours = m_LaterHours;
            m_LaterHours = clockHours + span;
            return { Action::ExtendForward, m_LaterHours };
        }
        if (clockHours < m_EarlierHours)
        {
            m_LaterHours = m_EarlierHours;
            m_EarlierHours = clockHours - span;
            return { Action::ExtendBackward, m_EarlierHours };
        }
        return {};
    }

    void SkyKeyframeSchedule::Retarget(f64 targetHours, f64 realSeconds)
    {
        if (!m_Valid)
            return;
        m_EarlierHours = m_ClockHours;
        m_LaterHours = std::isfinite(targetHours) ? targetHours : m_ClockHours;
        m_Retargeting = true;
        // The caller's frame has been sampled: a wall clock that is not a number
        // starts the blend at the last good one.
        m_RetargetStart = std::isfinite(realSeconds) ? realSeconds : m_LastRealSeconds;
    }

    f32 SkyKeyframeSchedule::BlendFactor() const
    {
        if (m_Retargeting)
            return static_cast<f32>(std::clamp((m_LastRealSeconds - m_RetargetStart) / kDriftSeconds, 0.0, 1.0));
        const f64 width = m_LaterHours - m_EarlierHours;
        if (!m_Valid || width <= 0.0)
            return 0.0f;
        return static_cast<f32>(std::clamp((m_ClockHours - m_EarlierHours) / width, 0.0, 1.0));
    }

    void SkyKeyframeSchedule::Reset()
    {
        *this = SkyKeyframeSchedule{};
    }
} // namespace OloEngine
