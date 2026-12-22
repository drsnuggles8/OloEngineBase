#pragma once

// What the rest of the simulation tells the resort's reputation (issue #1860), and
// the only part of it the rest may include. It has no way to read a reputation or
// the star rating: no guest decision may depend on either (G-03), so the code that
// decides for guests is not given a type that holds them.
// KestrelReputationTest's TheCodeThatDecidesForGuestsCannotSeeTheRating checks the
// includes.
//
// Most of the evidence is already counted, by the guests' day report and by the ski
// patrol's response times (#1857). These are the counts nobody else keeps, and the moment
// the day they belong to is over. In a world without KestrelReputationComponent FindInputs
// is null and every call here does nothing.

#include "Kestrel/Snow/KestrelSnowpack.h"

#include "OloEngine/Core/Base.h"

#include <string_view>

namespace OloEngine
{
    class Scene;
} // namespace OloEngine

namespace Kestrel::Reputation
{
    // What the guests' clock listener writes through this header.
    inline constexpr std::string_view kStateChannel = "Kestrel.ReputationState";

    // Counted since midnight. State: saved and digested.
    struct Inputs
    {
        u64 Runs = 0; // ski runs begun
        // The runs of these on each poor surface, judged where the guest judged it.
        u64 BareRuns = 0;
        u64 IcyRuns = 0;
        u64 CrudRuns = 0;
        u64 SoftRuns = 0;    // slush and wet snow
        u64 TooHardRuns = 0; // harder than the guest wanted, whatever the snow
        u64 CrowdedRuns = 0; // begun on a run past its comfortable number

        [[nodiscard]] auto operator==(const Inputs&) const -> bool = default;
    };

    // Today's counts of the scene's reputation, or null when it has none.
    [[nodiscard]] Inputs* FindInputs(OloEngine::Scene& scene);

    // A guest starts down a run.
    void CountRun(Inputs* inputs, Snow::Quality surface, bool tooHard, bool crowded);

    // The day that ends at midnight `now` is complete: rates it from the guests' day report,
    // Inputs and the patrol's record. The guests' listener calls it once whoever got home by
    // midnight is home, and before it and the ski patrol's listener reset what is read here.
    void CloseDay(OloEngine::Scene& scene, u64 now);
} // namespace Kestrel::Reputation
