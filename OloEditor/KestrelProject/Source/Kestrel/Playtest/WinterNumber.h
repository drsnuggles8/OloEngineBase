#pragma once

#include "OloEngine/Core/Base.h"

#include <functional>
#include <optional>
#include <string>
#include <string_view>

// The number that names a new sandbox's winter (#2169): the seed of its world. The New
// sandbox page shows it and lets the player type one, so two players can play the same
// winter and every new game is another one.
namespace Kestrel::WinterNumber
{
    // Offered numbers are short enough to read out; a typed one may be any world seed.
    inline constexpr u64 kLargestOffered = 999'999;
    inline constexpr u32 kMaxDigits = 20;

    // A random number whose first winter `isGood` accepts (Snow::IsGoodFirstWinter). About
    // two numbers in ten pass; after kMostRolls misses the last one is offered as it is.
    inline constexpr u32 kMostRolls = 64;
    struct Offered
    {
        u64 Number = 0;
        bool Good = false; // `isGood` accepted it
    };
    [[nodiscard]] Offered Offer(const std::function<u32()>& roll, const std::function<bool(u64)>& isGood);
    // What the New game page says about the number: a snowy winter only when a check has confirmed one.
    [[nodiscard]] std::string_view Describe(bool good);
    // A typed number: digits, with spaces around or between them. Empty for anything else.
    [[nodiscard]] std::optional<u64> Parse(std::string_view typed);
} // namespace Kestrel::WinterNumber
