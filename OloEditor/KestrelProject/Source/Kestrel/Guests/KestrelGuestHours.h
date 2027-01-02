#pragma once

// Guests and the opening hours of pistes (#2294). The routing tables hold only what is open, so
// nobody new starts down a closed piste (KestrelGuestRouting.cpp). What is left is here: who is still
// on such a piste, or at its top, skis down it all the same, and who finds everything closed waits for
// a piste that opens soon. Without opening hours none of it does anything.

#include "Kestrel/Guests/KestrelGuestsComponent.h"

#include "OloEngine/Core/Base.h"

#include <optional>

namespace OloEngine
{
    class Scene;
} // namespace OloEngine

namespace Kestrel::Guests
{
    // How long guests wait for a piste to open, and how far ahead those at home look.
    inline constexpr u32 kWaitForPisteSeconds = 3'600;
    // From how long before a piste closes a guest without a way up and down again says it is late.
    inline constexpr u32 kLateForPisteSeconds = 3'600;

    // The next step for a guest at `node` whom no open way takes home: down the closed piste it is on,
    // or the closest to it, as far as the next place from which an open way leads home. A lift, where
    // such a piste begins above. Null when it gets home without, and where there is no way at all.
    [[nodiscard]] const RoutingSegment* StepAfterHours(const RoutingCache& cache, u32 tier, u32 home, u32 node, u64 at, u64 close);

    // Seconds until the next piste the tier may ski opens, if that is at most kWaitForPisteSeconds away.
    [[nodiscard]] std::optional<u32> SecondsToNextPiste(const RoutingCache& cache, u32 tier, u64 at);

    // Whether a piste the tier may ski has closed for the day, or closes too soon for another ride: a guest
    // who finds nothing more goes home because it is late, not because the resort has nothing for it.
    [[nodiscard]] bool IsLateForPistes(const RoutingCache& cache, u32 tier, u64 at);

    // By how much the last piste has to close before the day ends for guests to mind.
    inline constexpr u32 kEarlySeconds = 3'600;

    // Whether that guest would still have skied: lifts run, every piste the tier may ski has closed for the day or
    // does so soon, and both that and `at` are kEarlySeconds or more before `end`.
    [[nodiscard]] bool ClosesEarly(const RoutingCache& cache, u32 tier, u64 at, u64 end);
    // When nobody expects to ski any more: the lifts stop at `close`, or it gets dark before.
    [[nodiscard]] u64 EndOfSkiing(const OloEngine::Scene& scene, u64 at, u64 close);
} // namespace Kestrel::Guests
