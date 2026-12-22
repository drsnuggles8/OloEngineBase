#pragma once

// What the rest of the simulation tells the resort's reputation (issue #1860), and
// the only part of it the rest may include. It has no way to read a reputation or
// the star rating: no guest decision may depend on either (G-03), so the code that
// decides for guests is not given a type that holds them.
// KestrelReputationTest's TheCodeThatDecidesForGuestsCannotSeeTheRating checks the
// includes.
//
// Most of the evidence is already counted by the guests' day report. These are the
// counts nobody else keeps. In a world without KestrelReputationComponent
// FindInputs is null and every call here does nothing.

#include "Kestrel/Snow/KestrelSnowpack.h"

#include "OloEngine/Core/Base.h"

namespace OloEngine
{
    class Scene;
} // namespace OloEngine

namespace Kestrel::Reputation
{
    // An injured guest reached within this long was reached promptly; one who
    // waited kSlowRescueSeconds or longer is as bad as it gets (EXP-05 placeholders).
    inline constexpr u64 kPromptRescueSeconds = 10 * 60;
    inline constexpr u64 kSlowRescueSeconds = 60 * 60;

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
        // Injured guests the patrol reached (#1857), and how long each waited past
        // kPromptRescueSeconds, at most up to kSlowRescueSeconds.
        u64 Rescues = 0;
        u64 RescueDelaySeconds = 0;

        [[nodiscard]] auto operator==(const Inputs&) const -> bool = default;
    };

    // Today's counts of the scene's reputation, or null when it has none.
    [[nodiscard]] Inputs* FindInputs(OloEngine::Scene& scene);

    // A guest starts down a run.
    void CountRun(Inputs* inputs, Snow::Quality surface, bool tooHard, bool crowded);

    // For the ski patrol (#1857), once per injured guest, when help reaches them:
    // the simulated seconds from the injury until then. A world whose patrol never
    // calls it is judged on its crashes and injuries alone.
    void CountRescue(OloEngine::Scene& scene, u64 responseSeconds);
} // namespace Kestrel::Reputation
