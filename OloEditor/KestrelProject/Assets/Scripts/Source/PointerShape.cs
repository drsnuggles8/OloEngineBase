using OloEngine;

namespace Kestrel
{
    /// <summary>KESTREL's mouse pointers (#2205). The game's front end draws them in the player's theme:
    /// Kestrel::Pointers::Shape (PointerShapes.h), by the same numbers.</summary>
    public enum PointerShape
    {
        Select = 0,
        /// <summary>A click builds or adds something here.</summary>
        Build = 1,
        /// <summary>A tool is chosen and a click would do nothing here.</summary>
        NotAllowed = 2,
        /// <summary>The ground moves with the pointer.</summary>
        Drag = 3,
        Turn = 4
    }

    internal static class PointerChoice
    {
        /// <summary>The pointer that says what the mouse does now. What the hand holds comes first, then
        /// the tool, and only on the mountain: over a panel the pointer selects.</summary>
        internal static PointerShape For(StrategyCameraGesture gesture, bool toolActive, bool onMountain, bool clickRefused)
        {
            if (gesture == StrategyCameraGesture.Turn)
                return PointerShape.Turn;
            if (gesture == StrategyCameraGesture.Grab)
                return PointerShape.Drag;
            if (!toolActive || !onMountain)
                return PointerShape.Select;
            return clickRefused ? PointerShape.NotAllowed : PointerShape.Build;
        }
    }
}
