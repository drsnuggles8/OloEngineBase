#pragma once

// A guest's energy (#2358, owner, 31 December 2026). Two values, both counted as what is used up:
//
//   strength (Experience::Spent)    the muscles': gone and back within minutes. It goes toward a level that what the guest
//                                   does demands, or back toward the floor the day has left it;
//   the day (Experience::Fatigue)   what only a long break and a meal bring back. It decides when a guest is exhausted.
//
// A lift that is held on to costs strength, more the longer and steeper it is. One that is sat in gives it back.
// Integers only (D-2). What an activity does is applied once when it ends, from its first and last second, so it comes out the
// same at every speed.

#include "OloEngine/Core/Base.h"

#include <algorithm>
#include <array>
#include <string_view>

namespace Kestrel::Guests::Energy
{
    // All of a guest's strength. 80 are one percent.
    inline constexpr u32 kFull = 8'000;

    // What a ride on a lift asks of a guest, by the lift's type. No study compares lifts; these are estimates from the pull on
    // the rider (its weight times the slope) and from how long a hand can hold (456 s at 15 % of its grip: PMC11707015; less
    // than 10 % can be held without end: Byström 1994). A chair's legs do no work (below 1 % muscle activity on 77 rides:
    // Alhammoud 2021), so whoever sits recovers nearly as fast as at rest (two time constants of 377 and 452 s: Ferguson 2010,
    // Skiba 2012).
    //
    // They stand here and not in LiftTypes.olocontent because any change of that file changes the content's fingerprint, and
    // a save is only loaded with the content it was made with.
    struct LiftEffort
    {
        std::string_view Type;
        u32 Level = 0;           // held on to: per mille of the strength it wears an average guest down to on the level
        u32 Steep = 0;           // and as much more at a slope of 100 %, by the slope's square
        u32 RestHalfSeconds = 0; // sat in: seconds in which half of what is missing comes back. 0: it is held on to
    };
    inline constexpr std::array<LiftEffort, 5> kLifts{ {
        { "kestrel.lift.rope_tow", 400, 6'000, 0 }, // the hands hold all of it
        { "kestrel.lift.t_bar", 250, 2'500, 0 },    // it pulls at the hips, and the legs only balance
        { "kestrel.lift.single_chair", 0, 0, 300 },
        { "kestrel.lift.double_chair", 0, 0, 300 },
        { "kestrel.lift.gondola", 0, 0, 210 }, // prepared: no such lift yet. Out of the wind, and the feet are down
    } };

    // Null for a type without a row, which KestrelEnergy.EveryLiftHasARow does not let through.
    [[nodiscard]] constexpr const LiftEffort* EffortOf(std::string_view type)
    {
        for (const LiftEffort& one : kLifts)
        {
            if (one.Type == type)
                return &one;
        }
        return nullptr;
    }

    inline constexpr u32 kLoadHalf = 300;   // seconds: half of the way to what an activity wears down to (estimate)
    inline constexpr u32 kStandHalf = 300;  // seconds: standing still at the top, for a queue or beside the run (estimate)
    inline constexpr u32 kMoveHalf = 360;   // seconds: in a queue, in a lesson, on foot (estimate)
    inline constexpr u32 kInsideHalf = 210; // seconds: sitting indoors or on a terrace (estimate)
    inline constexpr u32 kRunLevel = 500;   // per mille of the strength that a run as hard as the guest can ski wears down to (estimate)

    // The day's part, a second of each: 6.3 and 8.0 times the effort of sitting for skiing, 1.3 for standing in a line
    // (pacompendium.com). Holding on is an estimate between them.
    inline constexpr u32 kDaySkiing = 5;
    inline constexpr u32 kDayHolding = 2;
    inline constexpr u32 kDayStanding = 1;
    // The day has taken all of it at this many times the guest's stamina.
    inline constexpr u32 kDayOfStamina = 6;

    // Stops at the top of a lift: per mille of those who get off with their strength, and so much more with none.
    inline constexpr u32 kStopLeast = 150;
    inline constexpr u32 kStopMore = 550;
    inline constexpr u32 kStopFrom = 2'400; // strength used up from which more of them stop
    inline constexpr u32 kStopOver = 4'000; // and as much further until most do
    // How long: seconds with all of their strength, and as many more with none; half as long to half as long again.
    inline constexpr u32 kStopSeconds = 180;
    inline constexpr u32 kStopSecondsMore = 240;
    inline constexpr u32 kStopLongest = (kStopSeconds + kStopSecondsMore) * 3 / 2;
    // Of a hundred who stop beside a hut or restaurant that has a seat to spare, so many do it inside.
    inline constexpr u32 kStopInside = 30;

    // 2^16 x 2^(-k/256), by integer steps only.
    [[nodiscard]] constexpr std::array<u32, 256> MakeHalves()
    {
        std::array<u32, 256> weights{};
        u64 weight = 1ull << 32;
        for (u32& each : weights)
        {
            each = static_cast<u32>(weight >> 16);
            weight = (weight * 4'283'353'945ull) >> 32; // round(2^(-1/256) x 2^32)
        }
        return weights;
    }
    inline constexpr auto kHalves = MakeHalves();
    static_assert(kHalves[0] == 1u << 16 && kHalves[128] == 46'340);

    // What is left of `value` after `seconds`, if half of it goes every `half` seconds.
    [[nodiscard]] constexpr u32 Half(u32 value, u64 seconds, u32 half)
    {
        const u64 times = seconds / half;
        if (times >= 16)
            return 0;
        return static_cast<u32>((static_cast<u64>(value >> times) * kHalves[(seconds % half) * 256 / half]) >> 16);
    }

    // Strength used up after `seconds` of what wears down to `level`, which can be more than there is. Nobody recovers by it.
    [[nodiscard]] constexpr u32 Load(u32 spent, u32 level, u64 seconds)
    {
        return spent < level ? std::max(spent, std::min(kFull, level - Half(level - spent, seconds, kLoadHalf))) : spent;
    }

    // Strength used up after `seconds` of rest, down to `floor` at the best.
    [[nodiscard]] constexpr u32 Rest(u32 spent, u32 floor, u64 seconds, u32 half)
    {
        return spent > floor ? floor + Half(spent - floor, seconds, half) : spent;
    }

    // How much of its strength a ride wears a guest down to: a weak skier's more than a strong one's (1,300 to 700 per mille).
    // `length` and `rise` are the lift's, metres.
    [[nodiscard]] constexpr u32 LevelOf(const LiftEffort& lift, u32 skill, u32 length, u32 rise)
    {
        const u64 slope = std::min<u64>(static_cast<u64>(rise) * 1'000 / std::max(length, 1u), 2'000);
        const u64 level = lift.Level + lift.Steep * slope * slope / 1'000'000;
        const u64 factor = 1'300 - static_cast<u64>(std::min(skill, 1'000u)) * 600 / 1'000;
        return static_cast<u32>(level * factor * (kFull / 1'000) / 1'000);
    }

    // Strength used up after a ride of `seconds`. `floor` is the guest's rest floor.
    [[nodiscard]] constexpr u32 Ride(const LiftEffort& lift, u32 spent, u32 floor, u32 skill, u32 length, u32 rise, u64 seconds)
    {
        return lift.RestHalfSeconds ? Rest(spent, floor, seconds, lift.RestHalfSeconds) : Load(spent, LevelOf(lift, skill, length, rise), seconds);
    }

    // How much of its strength a run wears a guest down to, by how much harder than the guest skis it is (`challenge`).
    [[nodiscard]] constexpr u32 RunLevel(u32 skill, u32 challenge)
    {
        const i32 effort = std::clamp(1'000 + 2 * (static_cast<i32>(challenge) - static_cast<i32>(skill)), 500, 1'800);
        return static_cast<u32>(effort) * kRunLevel * (kFull / 1'000) / 1'000;
    }

    // How much of the day's energy is gone, of kFull. What the day leaves tired does not come back in minutes: two fifths of it
    // is the least a rest leaves used up (about 10 % after two hours; 13 % were measured after three: jsc.0b013e3181a2b55e).
    [[nodiscard]] constexpr u32 DayShare(u32 fatigue, u32 stamina)
    {
        return static_cast<u32>(std::min<u64>(kFull, static_cast<u64>(fatigue) * kFull / std::max<u64>(static_cast<u64>(kDayOfStamina) * stamina, 1)));
    }
    [[nodiscard]] constexpr u32 Floor(u32 fatigue, u32 stamina)
    {
        return DayShare(fatigue, stamina) * 2 / 5;
    }

    [[nodiscard]] constexpr u32 StopPermille(u32 spent)
    {
        return kStopLeast + std::min(kStopMore, (std::max(spent, kStopFrom) - kStopFrom) * kStopMore / kStopOver);
    }
    // `percent` is drawn from 50 to 150.
    [[nodiscard]] constexpr u32 StopSeconds(u32 spent, u32 percent)
    {
        return (kStopSeconds + spent * kStopSecondsMore / kFull) * percent / 100;
    }
} // namespace Kestrel::Guests::Energy
