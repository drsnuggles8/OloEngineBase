using System;
using System.Runtime.InteropServices;

namespace OloEngine
{
    /// <summary>World XZ focus limits, eye-to-focus distances, and the vertical ground
    /// search range in metres. Positions use the scene frame at the controller's first step.</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct StrategyCameraSettings
    {
        public Vector2 MinFocus, MaxFocus;
        public float MinDistance, MaxDistance, GroundBottom, GroundTop;
    }

    /// <summary>What the player does with the camera now. Mirrors the C++ StrategyCameraGesture.</summary>
    public enum StrategyCameraGesture
    {
        None = 0,
        /// <summary>Turning or tilting the view, with the right button or a key.</summary>
        Turn = 1,
        /// <summary>Moving the ground with the middle button.</summary>
        Grab = 2
    }

    /// <summary>
    /// A camera for looking at a landscape from above, on an unparented perspective camera in a 3D
    /// physics scene. The engine moves it once per displayed frame, not on the script's step: right drag
    /// turns and tilts round the place under the pointer, the wheel zooms to it, middle drag moves the
    /// ground, WASD, the arrows and the screen's edge move over it, Q/E and Page Up/Down turn and zoom
    /// round the middle of the view. A script places the camera and says each step what belongs to it.
    /// </summary>
    public sealed class StrategyCamera
    {
        private readonly ulong m_Camera;
        private StrategyCameraSettings m_Settings;

        public StrategyCamera(Entity camera, StrategyCameraSettings settings)
        {
            if (camera == null)
                throw new ArgumentNullException(nameof(camera));
            m_Camera = camera.ID;
            m_Settings = settings;
        }

        /// <summary>Look at a place from <paramref name="distance"/> metres: a cut, everything at rest. Yaw 0
        /// looks along -Z and grows to the left; pitch is the angle below the horizon.</summary>
        public void LookFrom(Vector3 focus, float yawRadians, float pitchRadians, float distance)
        {
            if (!InternalCalls.StrategyCamera_LookFrom(m_Camera, ref m_Settings, ref focus, yawRadians, pitchRadians, distance))
                throw new ArgumentException("The camera must be an unparented perspective camera, and its pose and limits finite.");
        }

        /// <summary>What belongs to the camera until the next call. <paramref name="keyboard"/>: the keys and
        /// the screen's edge, false while a text field has them. <paramref name="pointerOnWorld"/>: the
        /// pointer is on the world and on no panel, so a drag may start there. <paramref name="wheel"/>:
        /// false while the wheel scrolls something else. <paramref name="zoomKeys"/>: false while a panel
        /// uses the camera's zoom keys (Page Up and Page Down).</summary>
        public void Allow(bool keyboard, bool pointerOnWorld, bool wheel, bool zoomKeys = true) =>
            InternalCalls.StrategyCamera_Allow(keyboard, pointerOnWorld, wheel, zoomKeys);

        /// <summary>Share of the viewport height below which a right-press is a click (matches StrategyCameraControls::kClickShare).</summary>
        public const float ClickShare = 0.003f;

        /// <summary>What the player does with the camera now, to show the fitting pointer.</summary>
        public StrategyCameraGesture Gesture => (StrategyCameraGesture)InternalCalls.StrategyCamera_GetGesture();

        /// <summary>True while a right-drag camera turn holds the pointer past the click threshold.</summary>
        public static bool HoldsPointer => InternalCalls.StrategyCamera_HoldsPointer();

        public static bool IsOverViewport(Vector2 cursor, Vector2 viewport) =>
            cursor.X >= 0 && cursor.Y >= 0 && cursor.X < viewport.X && cursor.Y < viewport.Y;
    }
}
