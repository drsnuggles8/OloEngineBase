#pragma once

#include "OloEngine/Core/Base.h"

#include <optional>
#include <string>
#include <string_view>

// The number that names a new sandbox's winter (#2169): the seed of its world. The New
// sandbox page shows it and lets the player type one, so two players can play the same
// winter and every new game is another one.
namespace Kestrel::WinterNumber
{
    // A player's very first game: a fair winter, chosen from 131 played ones. The valley
    // run opens at Christmas and stays open into March (OloEditor/KestrelProject/docs/validation/first-winter.md).
    inline constexpr u64 kFirst = 1908;
    // Offered numbers are short enough to read out; a typed one may be any world seed.
    inline constexpr u64 kLargestOffered = 999'999;
    inline constexpr u32 kMaxDigits = 20;

    // The number to offer. `playedBefore`: a save is on this computer. `roll` is any
    // random number.
    [[nodiscard]] constexpr u64 Offer(bool playedBefore, u64 roll)
    {
        return playedBefore ? 1 + roll % kLargestOffered : kFirst;
    }
    // A typed number: digits, with spaces around or between them. Empty for anything else.
    [[nodiscard]] std::optional<u64> Parse(std::string_view typed);
} // namespace Kestrel::WinterNumber
