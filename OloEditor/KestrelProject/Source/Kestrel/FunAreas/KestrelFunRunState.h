#pragma once

// What a fun run remembers from day to day (issue #2185): how worn its pieces are and
// who rode it today. One per built run, in KestrelGuestsComponent, whose riders change
// it; saved and digested with the guests.

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <array>

namespace Kestrel::FunRuns
{
    // Fourteen curves and fifteen stretches with waves at most.
    inline constexpr u32 kMaxPieces = 32;
    inline constexpr u16 kWornOut = 1'000;

    struct RunState
    {
        u64 Run = 0;                        // the construction record
        u64 BuiltAt = 0;                    // when it was built: a rebuilt run starts fresh
        u64 NextStart = 0;                  // the second the next sled may start
        std::array<u16, kMaxPieces> Wear{}; // per piece, thousandths of its height gone
        // Owed fractions of a person at home who hears of it, and of one who comes (the economy's).
        u64 CandidateCredit = 0;
        u64 VisitCredit = 0;
        u64 RidesEver = 0;
        // Since 00:00 today.
        u32 Rides = 0;  // people carried down
        u32 Riders = 0; // different people
        u32 Again = 0;  // of them, how many rode a second time
        u32 Falls = 0;
        u32 TopSpeed = 0; // cm/s
        u64 FunSum = 0;   // over the rides
    };

    // How the evening crew left the run.
    struct Repair
    {
        u32 Pieces = 0; // that needed work
        u32 Done = 0;
    };
} // namespace Kestrel::FunRuns
