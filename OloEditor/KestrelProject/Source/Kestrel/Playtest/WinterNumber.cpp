#include "OloEnginePCH.h"

#include "Kestrel/Playtest/WinterNumber.h"

#include "OloEngine/Core/Log.h"

#include <charconv>

namespace Kestrel::WinterNumber
{
    Offered Offer(const std::function<u32()>& roll, const std::function<bool(u64)>& isGood)
    {
        u64 number = 0;
        for (u32 i = 0; i < kMostRolls; ++i)
        {
            number = 1 + roll() % kLargestOffered;
            if (isGood(number))
                return { number, true };
        }
        OLO_CORE_WARN("[Kestrel] No good first winter among {} random numbers; winter {} is offered as it is", kMostRolls, number);
        return { number, false };
    }

    std::string_view Describe(bool good)
    {
        return good ? "The offered number starts with a snowy winter, any other is left to chance. The same number always brings the same weather."
                    : "The same number always brings the same weather.";
    }

    std::optional<u64> Parse(std::string_view typed)
    {
        std::string digits;
        for (const char c : typed)
        {
            if (c != ' ')
                digits += c;
        }
        u64 number = 0;
        const char* end = digits.data() + digits.size();
        const auto [stopped, error] = std::from_chars(digits.data(), end, number);
        if (digits.empty() || error != std::errc{} || stopped != end)
            return std::nullopt;
        return number;
    }
} // namespace Kestrel::WinterNumber
