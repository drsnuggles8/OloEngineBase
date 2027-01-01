#include "OloEnginePCH.h"

#include "OloEngine/Gameplay/Strategy/StrategyCameraControls.h"

#include <algorithm>
#include <cmath>
#include <glm/gtc/constants.hpp>

namespace OloEngine
{
    namespace
    {
        // A drag as high as the viewport, at every resolution.
        constexpr f32 kTurnPerScreen = glm::pi<f32>();
        constexpr f32 kTiltPerScreen = glm::radians(100.0f);
        // Below this share of the height a press is a click.
        constexpr f32 kClickShare = 0.003f;
        // The screen's edge, as a share of the height and at least a few pixels.
        constexpr f32 kEdgeShare = 0.012f;
        constexpr f32 kEdgeLeast = 6.0f;
        constexpr f32 kZoomPerNotch = 0.22f;
        constexpr f32 kZoomPerSecond = 2.5f;
        constexpr f32 kTurnPerSecond = 1.0f;

        // 0 away from both ends, up to -1 and 1 at them.
        [[nodiscard]] f32 Edge(const f32 position, const f32 length, const f32 margin)
        {
            return std::clamp((position - (length - 1.0f - margin)) / margin, 0.0f, 1.0f) -
                   std::clamp((margin - position) / margin, 0.0f, 1.0f);
        }
    } // namespace

    void StrategyCameraControls::Release()
    {
        m_Gesture = StrategyCameraGesture::None;
        m_Turning = false;
        // A button still down when the camera is given back starts nothing until it is pressed again.
        m_HadTurnButton = true;
        m_HadGrabButton = true;
        m_EdgeArmed = false;
        m_HasWheel = false;
    }

    glm::vec2 StrategyCameraControls::EdgePan(const StrategyCameraSample& sample)
    {
        if (m_Gesture != StrategyCameraGesture::None)
        {
            m_EdgeArmed = false;
            return {};
        }
        const f32 margin = std::max(kEdgeLeast, sample.Viewport.y * kEdgeShare);
        const glm::vec2 edge{ Edge(sample.Pointer.x, sample.Viewport.x, margin), -Edge(sample.Pointer.y, sample.Viewport.y, margin) };
        const bool atEdge = std::abs(edge.x) > 0.0f || std::abs(edge.y) > 0.0f;
        if (!atEdge)
            m_EdgeArmed = true;
        return m_EdgeArmed && sample.EdgeMoves && sample.OverWorld && sample.Keyboard ? edge : glm::vec2(0.0f);
    }

    StrategyCameraIntent StrategyCameraControls::Read(const StrategyCameraSample& sample, const StrategyCameraOptions& options)
    {
        StrategyCameraIntent intent;
        if (sample.Viewport.x <= 0.0f || sample.Viewport.y <= 0.0f)
        {
            Release();
            return intent;
        }

        // A gesture starts with a press on the world and ends with its button, wherever the pointer
        // is by then. The first of the two buttons keeps the camera.
        const bool turnPressed = sample.TurnButton && !m_HadTurnButton;
        const bool grabPressed = sample.GrabButton && !m_HadGrabButton;
        m_HadTurnButton = sample.TurnButton;
        m_HadGrabButton = sample.GrabButton;
        // On the frame a turn ends its pointer still is where the hand ran on to.
        const bool turnEnded = m_Gesture == StrategyCameraGesture::Turn && !sample.TurnButton;
        const bool ended = turnEnded || (m_Gesture == StrategyCameraGesture::Grab && !sample.GrabButton);
        if (ended)
        {
            m_Gesture = StrategyCameraGesture::None;
            m_Turning = false;
        }
        if (m_Gesture == StrategyCameraGesture::None && sample.OverWorld && (turnPressed || grabPressed))
        {
            m_Gesture = turnPressed ? StrategyCameraGesture::Turn : StrategyCameraGesture::Grab;
            m_Pressed = m_Pointer = sample.Pointer;
        }

        if (m_Gesture == StrategyCameraGesture::Turn)
        {
            // What was moved before the press became a drag counts too, so nothing is lost.
            const glm::vec2 from = m_Turning ? m_Pointer : m_Pressed;
            const glm::vec2 share = (sample.Pointer - from) / sample.Viewport.y;
            m_Turning = m_Turning || glm::length(share) >= kClickShare;
            // Further than the screen in one frame is the pointer being put somewhere, not a hand.
            if (m_Turning && glm::length(share) <= 1.0f)
            {
                const f32 speed = std::isfinite(options.TurnSpeed) ? std::clamp(options.TurnSpeed, 0.1f, 5.0f) : 1.0f;
                intent.Turn = { share.x * kTurnPerScreen * speed * (options.InvertTurn ? -1.0f : 1.0f),
                                share.y * kTiltPerScreen * speed * (options.InvertTilt ? -1.0f : 1.0f) };
            }
        }
        intent.Gesture = m_Gesture;
        // The place a turn holds is where the button went down.
        intent.Pointer = (m_Gesture == StrategyCameraGesture::Turn || turnEnded ? m_Pressed : sample.Pointer) / sample.Viewport;

        const f64 notches = m_HasWheel ? sample.WheelTotal - m_WheelTotal : 0.0;
        m_WheelTotal = sample.WheelTotal;
        m_HasWheel = true;
        if ((sample.OverWorld && !sample.WheelTaken) || m_Gesture != StrategyCameraGesture::None)
            intent.WheelZoom = static_cast<f32>(-notches) * kZoomPerNotch;

        const glm::vec2 edge = ended ? glm::vec2(0.0f) : EdgePan(sample);
        if (sample.Keyboard)
        {
            intent.PanRate = glm::vec2(sample.Right, sample.Forward) + edge;
            intent.TurnRate = sample.TurnRight * kTurnPerSecond;
            intent.ZoomRate = sample.ZoomOut * kZoomPerSecond;
        }
        m_Pointer = sample.Pointer;
        return intent;
    }
} // namespace OloEngine
