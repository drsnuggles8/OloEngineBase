#pragma once

#include "OloEngine/Core/Base.h"

#include <string_view>

namespace OloEngine
{
    class GameModuleRegistry;
} // namespace OloEngine

namespace Kestrel
{
    // Names the probe registers under. Constants, so the module's code, its tests
    // and (by hand-kept mirror) its C# wrappers cannot drift into two spellings.
    namespace Probe
    {
        // Scheduler systems.
        inline constexpr std::string_view kSimulateSystem = "Kestrel.Probe";
        inline constexpr std::string_view kAnchorSystem = "Kestrel.ProbeAnchor";
        inline constexpr std::string_view kPublishSystem = "Kestrel.ProbeView";

        // Scheduler channels: the probes' simulated state, and the published view.
        inline constexpr std::string_view kStateChannel = "Kestrel.ProbeState";
        inline constexpr std::string_view kViewChannel = "Kestrel.ProbeView";

        // Command and its limits.
        inline constexpr std::string_view kSetRateCommand = "Kestrel.SetProbeRate";
        inline constexpr f32 kMinRate = 0.0f;
        inline constexpr f32 kMaxRate = 1000.0f;

        // State view: one row per probe, ordered by entity id.
        inline constexpr std::string_view kView = "Kestrel.Probes";
        inline constexpr std::string_view kViewEntityId = "EntityId";       // u64
        inline constexpr std::string_view kViewRate = "Rate";               // f32
        inline constexpr std::string_view kViewAccumulated = "Accumulated"; // f32
        inline constexpr std::string_view kViewTicks = "Ticks";             // u32
    } // namespace Probe

    // Payload of Kestrel.SetProbeRate. Mirrored field for field by
    // Kestrel.SetProbeRatePayload in Assets/Scripts/Source/Probe/KestrelProbes.cs;
    // a size mismatch is refused at submit.
    struct SetProbeRateCommand
    {
        u64 Entity = 0;
        f32 Rate = 0.0f;
        u32 Reserved = 0; // explicit, so the struct has no padding to leave uninitialised
    };
    static_assert(sizeof(SetProbeRateCommand) == 16, "mirrored by SetProbeRatePayload in KestrelProbes.cs");

    // Adds the probe's two systems, its command and its state view. The probe
    // COMPONENT is registered by the generated code; this is everything else.
    void RegisterProbe(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel
