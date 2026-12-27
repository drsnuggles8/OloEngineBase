using System.Runtime.CompilerServices;

namespace Kestrel
{
    internal static partial class InternalCalls
    {
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool Interface_GetHidden();
    }
}

namespace Kestrel.UI
{
    /// <summary>Whether the player hid everything over the mountain (#2347, HiddenInterface.h; picture mode does too).
    /// The scripts run on, so what is open stays open and nothing that happens is missed. But only the camera's and
    /// the clock's keys mean anything then: whatever else would act on something nobody sees.</summary>
    internal static class InterfaceState
    {
        internal static bool Hidden => InternalCalls.Interface_GetHidden();
    }
}
