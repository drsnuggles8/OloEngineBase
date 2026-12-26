#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Scene/ComponentReflection.h"

namespace Kestrel::Goals
{
    // The steps of a new game's first weeks, one after another (owner decision of
    // 2026-12-25, #2285). Mirrored by GoalStep in Assets/Scripts/Source/UI/GoalList.cs.
    enum class Step : u32
    {
        BuildLift,
        OpenLiftAndPiste,
        TicketOffice,
        SeasonStart,
        FeedGuests, // owner decision of 2026-12-26
        Done,
        Count
    };
} // namespace Kestrel::Goals

namespace Kestrel
{
    // How far the player is with the goals on the screen, on the world entity. Saved,
    // because a step that is over stays over: what stands in the resort cannot tell.
    // Presentation: no rule of the simulation reads it, so it is not in the state digest.
    struct KestrelGoalsComponent
    {
        OLO_SERIALIZE(Skip)
        Goals::Step Step = Goals::Step::BuildLift;
        // The player folded the list up to its title.
        OLO_SERIALIZE(Skip)
        bool Folded = false;
        // When the way to food was last looked for: once a tick and after a change to what
        // stands. Not saved.
        OLO_SERIALIZE(Skip)
        u64 FoodLookedAt = ~0ull;
        OLO_SERIALIZE(Skip)
        u64 FoodLookedRevision = ~0ull;
    };
} // namespace Kestrel
