#pragma once

#include "Kestrel/Reputation/KestrelReputationInputs.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Scene/ComponentReflection.h"

#include <array>

namespace Kestrel::Reputation
{
    // What a resort is known for (G-11). Mirrored by ReputationCategory in
    // Assets/Scripts/Source/Reputation/ReputationView.cs.
    enum class Category : u8
    {
        Snow,    // what guests skied on
        Pistes,  // runs that suit them, with room
        Lifts,   // waiting
        Comfort, // food, warmth and rest
        Value,   // the pass against their budget
        Safety,  // crashes, injuries and getting home
        Count
    };
    inline constexpr u32 kCategories = static_cast<u32>(Category::Count);

    // What costs a category its reputation. A category starts at full marks and
    // loses points to its causes and to nothing else, so "what drives it" is the
    // model and not a second guess at it. Mirrored by ReputationCause in
    // Assets/Scripts/Source/Reputation/ReputationView.cs.
    enum class Cause : u8
    {
        BareRuns,
        IcyRuns,
        CrudRuns,
        SoftRuns,
        TooHardRuns,
        CrowdedRuns,
        NothingToSki, // left because nothing open suited them
        LongWaits,    // the lift queues, by how long they took on average
        Hunger,
        Cold,
        Fatigue,
        DearPass,
        Crashes,
        Injuries,
        SlowRescue,  // the injured waited for the patrol (#1857)
        Stranded,    // brought home by staff
        PistesEarly, // went home because their pistes closed long before the lifts (#2294)
        Count
    };
    inline constexpr u32 kCauses = static_cast<u32>(Cause::Count);

    // What guests have lived through, recent days counting most: each base (guests,
    // runs) and each cause's share of it, in 1/kEvidenceScale. A base and its causes
    // fade together, so their ratio is a weighted average of the days.
    struct Evidence
    {
        u64 Guests = 0;
        u64 Runs = 0;
        std::array<u64, kCauses> Causes{};

        [[nodiscard]] auto operator==(const Evidence&) const -> bool = default;
    };

    // One day with guests, as it was closed at its midnight.
    struct RatedDay
    {
        u64 DayStart = 0; // simulated second of the day's own midnight
        u64 Guests = 0;
        u32 Rating = 0;                        // the resort's rating after the day, 0 to 1000
        u32 DayRating = 0;                     // the day on its own
        std::array<u32, kCategories> Scores{}; // each category after the day; kNoScore without evidence

        [[nodiscard]] auto operator==(const RatedDay&) const -> bool = default;
    };

    inline constexpr u32 kNoScore = ~0u;
    // More than a season of them, with the last days of the season before: the season's end
    // says what the rating was before its first day (#2179).
    inline constexpr i32 kMaxRatedDays = 200;
    // The newest of them are in the state digest (Economy::kDigestedBusinessDays says why).
    inline constexpr i32 kDigestedRatedDays = 60;
} // namespace Kestrel::Reputation

namespace Kestrel
{
    // How the resort is regarded (issue #1860): reputation by category, from what
    // its guests experienced. The star rating is worked out from it on demand and
    // is not stored, except in the day log.
    //
    // Its presence switches reputation on. A world without it counts nothing,
    // publishes no rows and plays exactly as before; one with it plays exactly the
    // same too, because nothing in the simulation reads it. Three ways to add it:
    // author it in a scene, start a new world with `"reputation": 1`
    // (World::NewWorld), or call Reputation::Ensure.
    struct KestrelReputationComponent
    {
        // ── State (saved and digested) ───────────────────────────────────────

        OLO_SERIALIZE(Skip)
        Reputation::Inputs Today;

        OLO_SERIALIZE(Skip)
        Reputation::Evidence Memory;

        // Every guest of every closed day: the resort is rated from
        // Reputation::Tuning::kMinimumGuests on.
        OLO_SERIALIZE(Skip)
        u64 GuestsRated = 0;

        // The days with guests since it is rated, oldest first, at most kMaxRatedDays.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Reputation::RatedDay> Days;

        // ── Publisher bookkeeping (neither saved nor digested) ───────────────

        OLO_SERIALIZE(Skip)
        u64 Revision = 0;

        // The reputation, guest and patrol revisions the views were published from.
        OLO_SERIALIZE(Skip)
        std::array<u64, 3> Published{ ~0ull, ~0ull, ~0ull };

        OLO_SERIALIZE(Skip)
        bool ViewErrorReported = false;
    };
} // namespace Kestrel
