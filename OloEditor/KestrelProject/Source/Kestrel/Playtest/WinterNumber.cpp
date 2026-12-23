#include "OloEnginePCH.h"

#include "Kestrel/Playtest/WinterNumber.h"

#include <charconv>

namespace Kestrel::WinterNumber
{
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
