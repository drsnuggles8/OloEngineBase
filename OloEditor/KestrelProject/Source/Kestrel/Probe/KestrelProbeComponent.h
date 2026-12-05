#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Scene/ComponentReflection.h"

namespace Kestrel
{
    // The game module's self-test component (issue #1731). It carries no game rule;
    // it exists so that every link of the module path has something real to carry:
    // an authored value (Rate) that is saved with the scene and shown in the
    // inspector, a system that turns it into simulated state (Accumulated, Ticks),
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
        OLO_PROPERTY()
        OLO_SERIALIZE(Skip)
        f32 Accumulated = 0.0f;

        // Simulation steps this probe has been through. Runtime state, as above.
        OLO_PROPERTY()
        OLO_SERIALIZE(Skip)
        u32 Ticks = 0;
    };
} // namespace Kestrel
