using System.Runtime.CompilerServices;

namespace Kestrel
{
    internal static partial class InternalCalls
    {
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern uint Guests_GetWalk(float x, float z, out uint seconds);
    }

    /// <summary>How guests come to a lift from the coach stop (#2209), in one line for the build tool.</summary>
    internal static class ValleyWalk
    {
        /// <summary>Value for value what the module answers.</summary>
        internal enum Way : uint
        {
            NoCoach = 0,
            OnFoot = 1,
            TooFar = 2,
            None = 3
        }

        /// <summary>The line for a station at an absolute point, or "" where guests do not come by coach.</summary>
        internal static string Note(float x, float z)
        {
            var way = (Way)InternalCalls.Guests_GetWalk(x, z, out uint seconds);
            return Text(way, seconds);
        }

        internal static string Text(Way way, uint seconds)
        {
            uint minutes = seconds <= 60 ? 1 : (seconds + 59) / 60;
            switch (way)
            {
                case Way.OnFoot:
                    return $"{minutes} min on foot from the coach";
                case Way.TooFar:
                    return $"{minutes} min on foot from the coach: too far. Guests come here only by a run.";
                case Way.None:
                    return "Nobody walks up here. Guests come only by a run.";
                default:
                    return "";
            }
        }
    }
}
