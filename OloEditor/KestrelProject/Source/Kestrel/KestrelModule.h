#pragma once

// KESTREL's native game module: the entry point the engine calls, and the one place
// that lists what the module is made of. See ../CMakeLists.txt for how it is built
// and docs/guides/native-game-module.md for what belongs here.
//
// The entry point itself is OloEngine::RegisterGameModule, declared by the engine
// (OloEngine/Project/GameModule/GameModule.h) and defined in KestrelModule.cpp.

#include "OloEngine/Core/Base.h"

#include <string_view>

namespace Kestrel
{
    // The name Kestrel.oloproj asks for in `GameModule:`. Decided by this module's
    // CMake target (olo_add_game_module(Kestrel ...)); repeated here for the tests.
    inline constexpr std::string_view kModuleName = "Kestrel";

    // KESTREL's save version (#1755, GameModuleRegistry::SetSaveVersion): one
    // number for the layout of every save block the module writes. A save older
    // than kOldestSaveVersion or newer than this one is refused, backed up and
    // reported; there are no migrations until release (decision D-6). Bump it once per PR that changes any block's
    // layout, in the same change as that block's own version.
    // 1: clock 3, simulation 2, probe 2, ledger 3, construction 4, research 1,
    //    piste network 2, weather 2, lifts 1 (#1755, #1743).
    // 2: construction 5 (generic records with deltas), ledger 4 (NextAssetId) (#1990).
    // 3: guests 1 (#1745).
    // 4: snowpack 1 (#1737).
    // 5: snowpack 2 (sector flux history for #1738 and #1739).
    // 6: guest needs, incidents and satisfaction (#1746).
    // 7: construction 6 (a lift's engineered supports, #1741).
    // 8: named trail design and redo (#1742).
    // 9: economy 1 (pass prices, demand, loans and distress, #1751).
    // 10: lift operator contracts and payroll (#1750).
    // 11: construction 8 removes paid piste tests (#2068).
    // 12: snowpack 3 saves overnight orders and reservoir storage (#1738).
    // 13: economy 2 (market size and the business day log, #1866).
    // 15: reputation 1 (#1860), ski patrol 1 and a guest's injury states (#1857), ski
    //     school 1 and guests in a lesson (#1859). 14, before it on the way to one release:
    //     signs 1 (moved and removed signs, #2186), and lifts 3 (the seat the front of the
    //     queue missed, #2191).
    // 16: construction 9 (level pads: several deltas a record, ground sources, #2157).
    // 17: snowpack 4 (whether each run has the snow it needs, #2169).
    // 19: goals 1 (how far a new game's goals are, #2285), and slower speeds in the clock's
    //     block (#2283).
    // 20: guests 3 (their way in and out and the coaches' runs, #2209). It was planned as 18,
    //     a number no build on master ever wrote.
    // 21: guests 4 (why a guest stands about, and its breaks because of a queue) and economy 3
    //     (word of mouth, #2293).
    // 22: guests 5 (seats in restaurants and huts, #2318).
    // 23: lifts 4 (a lift's speed in wind, and when each rider on its line got on, #1864).
    // 25: names 1 (the player's names for lifts, pistes and buildings, #2286). 24 is
    //     another branch's.
    // 26: guests 6 (a guest's strength, #2358).
    // 27: construction 10 and guests 7 (a hut's extension, its own meals, who came past a stop, #2318).
    // 29: piste network 3, guests 8 and reputation 2 (the pistes' opening hours, #2294). 28 is another branch's.
    inline constexpr u32 kSaveVersion = 29;

    // The oldest version this build still reads. 27 and 28 have no opening hours: every piste follows the lifts. That
    // old reading (here and in PisteHours::Serialize) goes when the saves of that time are no longer needed for tests.
    // Still older saves lack construction 10, and the content they were made
    // with had no price for a hut's extension, so they would be refused for their content too.
    inline constexpr u32 kOldestSaveVersion = 27;
} // namespace Kestrel
