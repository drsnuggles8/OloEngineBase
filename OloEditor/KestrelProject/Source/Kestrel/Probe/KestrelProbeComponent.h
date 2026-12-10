#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Scene/ComponentReflection.h"

namespace Kestrel
{
    // The game module's self-test component (issue #1731). It carries no game rule;
    // it exists so that every link of the module path has something real to carry:
    // an authored value (Rate) that is saved with the scene and shown in the
    // inspector, a system that turns it into simulated state (Accumulated, Ticks)
    // as a function of the clock's simulated time,
    // a command that is the only way to change Rate at run time, and a state view
    // that is the only way C# sees the result.
    //
    // It stays as the module's smoke test once real simulation components exist.
    struct KestrelProbeComponent
    {
        // Units accumulated per simulated second. Authored in the editor; at run
        // time only the Kestrel.SetProbeRate command changes it.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1000.0f)
        f32 Rate = 1.0f;

        // Runtime state, written by the Kestrel.Probe system only. Not saved with
        // the scene (a scene is authored data); saved with a save-game.
        //
        // A function of simulated time, never of engine steps (D-4): at simulated
        // second Now it is AccumulatedAtRateSince + Rate * (Now - RateSince),
        // computed in one expression, so no grouping of steps or speed changes it.
        OLO_PROPERTY()
        OLO_SERIALIZE(Skip)
        f32 Accumulated = 0.0f;

        // Clock ticks this probe has been through. Runtime state, as above.
        OLO_PROPERTY()
        OLO_SERIALIZE(Skip)
        u32 Ticks = 0;

        // Where the current Rate took effect: the simulated second, and Accumulated
        // and Ticks there. A rate command moves them to its instant. A new probe is
        // unanchored (~0) until the start of its first simulation step anchors it
        // at that instant: a probe added mid-world accrues from then, not from 0.
        OLO_SERIALIZE(Skip)
        u64 RateSince = ~0ull;
        OLO_SERIALIZE(Skip)
        f32 AccumulatedAtRateSince = 0.0f;
        OLO_SERIALIZE(Skip)
        u32 TicksAtRateSince = 0;
    };
} // namespace Kestrel
