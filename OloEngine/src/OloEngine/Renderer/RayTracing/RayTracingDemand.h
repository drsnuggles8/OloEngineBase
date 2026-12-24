#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/RendererMemoryBudget.h"

#include <array>
#include <string_view>
#include <utility>

// Who traces rays this frame, and what they trace (issue #2167).
//
// Decided once per scene extraction, before anything only rays read is
// extracted: by Renderer3D::BeginGPUSceneExtraction, and for the shadow tier by
// the scene's light gather, which every such producer runs after. The producers
// that exist only for rays (the crowd's proxy records, the virtual meshes'
// proxies, vegetation and coat proxies) and the acceleration-structure build
// read that one answer, so a frame either prepares everything a ray can hit or
// nothing at all.
//
// A new pass that traces the scene's TLAS adds itself here. Without that the
// structure is not built on a frame where it is the only one tracing.
namespace OloEngine::RayTracing
{
    enum class Consumer : u8
    {
        RayTracedShadows = 0,
        RayTracedReflections,
        ReSTIRDI,
        ReSTIRGI,
        ReSTIRPT,
        PathTracer,
        Probe,    // olo_rt_trace_ray (RayTracingProbe)
        Explicit, // Renderer3D::ScopedRayTracingRequest
        COUNT
    };

    [[nodiscard]] constexpr std::string_view ToString(Consumer consumer)
    {
        switch (consumer)
        {
            case Consumer::RayTracedShadows:
                return "RayTracedShadows";
            case Consumer::RayTracedReflections:
                return "RayTracedReflections";
            case Consumer::ReSTIRDI:
                return "ReSTIRDI";
            case Consumer::ReSTIRGI:
                return "ReSTIRGI";
            case Consumer::ReSTIRPT:
                return "ReSTIRPT";
            case Consumer::PathTracer:
                return "PathTracer";
            case Consumer::Probe:
                return "Probe";
            case Consumer::Explicit:
                return "Explicit";
            case Consumer::COUNT:
                break;
        }
        return "Unknown";
    }

    struct Demand
    {
        u32 Consumers = 0u; ///< One bit per Consumer.
        /// The shadow tier's setting is on. It traces only for lights that ask,
        /// so it is no consumer until LightsRequestTracedShadows.
        bool ShadowTierArmed = false;

        constexpr void Add(Consumer consumer)
        {
            Consumers |= 1u << std::to_underlying(consumer);
        }
        [[nodiscard]] constexpr bool Has(Consumer consumer) const
        {
            return (Consumers & (1u << std::to_underlying(consumer))) != 0u;
        }
        // Something traces the scene: its ray-only records are written and its
        // acceleration structures are built.
        [[nodiscard]] constexpr bool Any() const
        {
            return Consumers != 0u;
        }
        // At least one light of the frame asked for ray-traced shadows. That
        // makes an armed shadow tier a consumer. Without the tier the request
        // traces nothing (#1259).
        constexpr void LightsRequestTracedShadows()
        {
            if (ShadowTierArmed)
                Add(Consumer::RayTracedShadows);
        }
        // Whether vegetation and the coats build their proxies (#1259). Only the
        // shadow tier and the reflections read those.
        [[nodiscard]] constexpr bool WantsVegetationAndCoats() const
        {
            return Has(Consumer::RayTracedReflections) || Has(Consumer::RayTracedShadows);
        }

        [[nodiscard]] constexpr auto operator==(const Demand&) const -> bool = default;
    };

    // The part of a demand one view's settings make. `techniques` is the view's
    // MemoryQualityConfig::Techniques as the memory budget realised it, which
    // already holds only what can run there: every ray-traced technique but the
    // path tracer needs the Deferred path, and all of them a ray-tracing backend.
    //
    // The shadow tier comes back armed, not as a consumer. The other tiers count
    // from their setting alone: whether ReSTIR stands down is decided from the
    // emitters and structures of the frame it would trace, so asking that first
    // would switch it off for good.
    [[nodiscard]] constexpr Demand DemandFromTechniques(u32 techniques)
    {
        constexpr std::array<std::pair<MemoryTechnique, Consumer>, 5> kTracing{ {
            { MemoryTechnique::RayTracedReflections, Consumer::RayTracedReflections },
            { MemoryTechnique::ReSTIRDI, Consumer::ReSTIRDI },
            { MemoryTechnique::ReSTIRGI, Consumer::ReSTIRGI },
            { MemoryTechnique::ReSTIRPT, Consumer::ReSTIRPT },
            { MemoryTechnique::PathTracer, Consumer::PathTracer },
        } };
        Demand demand;
        demand.ShadowTierArmed = (techniques & MemoryTechniqueBit(MemoryTechnique::RayTracedShadows)) != 0u;
        for (const auto& [technique, consumer] : kTracing)
        {
            if ((techniques & MemoryTechniqueBit(technique)) != 0u)
                demand.Add(consumer);
        }
        return demand;
    }
} // namespace OloEngine::RayTracing
