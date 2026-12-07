#include "OloEnginePCH.h"

#include "Kestrel/Time/KestrelCalendar.h"

#include <algorithm>
#include <format>
#include <limits>

namespace Kestrel::Calendar
{
    namespace
    {
        // Civil date from days since 1970-01-01 (H. Hinnant, "chrono-Compatible
        // Low-Level Date Algorithms"): exact for every date in range, no tables.
        void CivilFromDays(i64 z, i32& year, u32& month, u32& day) noexcept
        {
            z += 719'468;
            const i64 era = (z >= 0 ? z : z - 146'096) / 146'097;
            const auto doe = static_cast<u32>(z - era * 146'097);
            const u32 yoe = (doe - doe / 1460 + doe / 36'524 - doe / 146'096) / 365;
            const u32 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
            const u32 mp = (5 * doy + 2) / 153;
            day = doy - (153 * mp + 2) / 5 + 1;
            month = mp < 10 ? mp + 3 : mp - 9;
            year = static_cast<i32>(static_cast<i64>(yoe) + era * 400 + (month <= 2 ? 1 : 0));
        }

        [[nodiscard]] i64 EpochDay(const CalendarConfig& config) noexcept
        {
            return DaysFromCivil(config.StartYear, config.StartMonth, config.StartDay);
        }

        // Month and day as one ordered number (December 15 = 1215).
        [[nodiscard]] constexpr u32 MonthDayKey(u32 month, u32 day) noexcept
        {
            return month * 100 + day;
        }
    } // namespace

    bool IsLeapYear(i32 year) noexcept
    {
        return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    }

    u32 DaysInMonth(i32 year, u32 month) noexcept
    {
        constexpr u32 kDays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
        if (month < 1 || month > 12)
            return 0;
        return month == 2 && IsLeapYear(year) ? 29u : kDays[month - 1];
    }

    i64 DaysFromCivil(i32 year, u32 month, u32 day) noexcept
    {
        const i64 y = static_cast<i64>(year) - (month <= 2 ? 1 : 0);
        const i64 era = (y >= 0 ? y : y - 399) / 400;
        const auto yoe = static_cast<u32>(y - era * 400);
        const u32 doy = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
        const u32 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
        return era * 146'097 + static_cast<i64>(doe) - 719'468;
    }

    CalendarDate DateOf(u64 simSeconds, const CalendarConfig& config) noexcept
    {
        CalendarDate date;
        const i64 day = EpochDay(config) + static_cast<i64>(simSeconds / kSecondsPerDay);
        CivilFromDays(day, date.Year, date.Month, date.Day);
        date.DayOfYear = static_cast<u32>(day - DaysFromCivil(date.Year, 1, 1)) + 1;
        date.SecondOfDay = static_cast<u32>(simSeconds % kSecondsPerDay);
        return date;
    }

    u64 SecondsOf(i32 year, u32 month, u32 day, u32 secondOfDay, const CalendarConfig& config) noexcept
    {
        const i64 days = DaysFromCivil(year, month, day) - EpochDay(config);
        if (days < 0)
            return 0;
        return static_cast<u64>(days) * kSecondsPerDay + secondOfDay;
    }

    Season SeasonOf(u32 month) noexcept
    {
        switch (month)
        {
            case 12:
            case 1:
            case 2:
                return Season::Winter;
            case 3:
            case 4:
            case 5:
                return Season::Spring;
            case 6:
            case 7:
            case 8:
                return Season::Summer;
            default:
                return Season::Autumn;
        }
    }

    bool IsSkiSeasonDay(u32 month, u32 day, const CalendarConfig& config) noexcept
    {
        const u32 key = MonthDayKey(month, day);
        const u32 open = MonthDayKey(config.SkiSeasonOpenMonth, config.SkiSeasonOpenDay);
        const u32 close = MonthDayKey(config.SkiSeasonCloseMonth, config.SkiSeasonCloseDay);
        if (open < close)
            return key >= open && key < close;
        return key >= open || key < close; // the season wraps the new year
    }

    OperatingPhase PhaseAt(u64 simSeconds, const CalendarConfig& config) noexcept
    {
        const CalendarDate date = DateOf(simSeconds, config);
        if (!IsSkiSeasonDay(date.Month, date.Day, config))
            return OperatingPhase::OffSeason;
        if (date.SecondOfDay >= config.LiftsOpenSecond && date.SecondOfDay < config.LiftsCloseSecond)
            return OperatingPhase::LiftsOpen;
        return OperatingPhase::Night;
    }

    PhaseSeconds PhaseSecondsBetween(u64 from, u64 to, const CalendarConfig& config) noexcept
    {
        PhaseSeconds out;
        if (to <= from)
            return out;
        const i64 epochDay = EpochDay(config);
        for (u64 dayStart = from - from % kSecondsPerDay; dayStart < to; dayStart += kSecondsPerDay)
        {
            const u64 a = std::max(from, dayStart);
            const u64 b = std::min(to, dayStart + kSecondsPerDay);
            i32 year = 0;
            u32 month = 0;
            u32 day = 0;
            CivilFromDays(epochDay + static_cast<i64>(dayStart / kSecondsPerDay), year, month, day);
            if (!IsSkiSeasonDay(month, day, config))
            {
                out.OffSeason += b - a;
                continue;
            }
            const u64 open = dayStart + config.LiftsOpenSecond;
            const u64 close = dayStart + config.LiftsCloseSecond;
            const u64 liftsFrom = std::clamp(open, a, b);
            const u64 liftsTo = std::clamp(close, a, b);
            out.LiftsOpen += liftsTo - liftsFrom;
            out.Night += (b - a) - (liftsTo - liftsFrom);
        }
        return out;
    }

    u64 CeilToTick(u64 simSeconds, const CalendarConfig& config) noexcept
    {
        const u64 tick = config.TickSeconds;
        const u64 remainder = simSeconds % tick;
        if (remainder == 0)
            return simSeconds;
        const u64 up = tick - remainder;
        return simSeconds > std::numeric_limits<u64>::max() - up ? std::numeric_limits<u64>::max() : simSeconds + up;
    }

    const char* SeasonName(Season season) noexcept
    {
        switch (season)
        {
            case Season::Winter:
                return "Winter";
            case Season::Spring:
                return "Spring";
            case Season::Summer:
                return "Summer";
            case Season::Autumn:
                return "Autumn";
        }
        return "?";
    }

    const char* PhaseName(OperatingPhase phase) noexcept
    {
        switch (phase)
        {
            case OperatingPhase::LiftsOpen:
                return "LiftsOpen";
            case OperatingPhase::Night:
                return "Night";
            case OperatingPhase::OffSeason:
                return "OffSeason";
        }
        return "?";
    }
} // namespace Kestrel::Calendar

namespace Kestrel
{
    bool IsCalendarConfigUsable(const CalendarConfig& config) noexcept
    {
        const auto isDate = [](u32 month, u32 day, i32 year)
        { return month >= 1 && month <= 12 && day >= 1 && day <= Calendar::DaysInMonth(year, month); };
        return config.StartYear >= 1 && config.StartYear <= 9999 && isDate(config.StartMonth, config.StartDay, config.StartYear) &&
               config.TickSeconds != 0 && kSecondsPerDay % config.TickSeconds == 0 &&
               isDate(config.SkiSeasonOpenMonth, config.SkiSeasonOpenDay, 2000) && isDate(config.SkiSeasonCloseMonth, config.SkiSeasonCloseDay, 2000) &&
               !(config.SkiSeasonOpenMonth == config.SkiSeasonCloseMonth && config.SkiSeasonOpenDay == config.SkiSeasonCloseDay) &&
               config.LiftsOpenSecond != 0 && config.LiftsCloseSecond < kSecondsPerDay && config.LiftsOpenSecond < config.LiftsCloseSecond;
    }

    std::string ValidateCalendarConfig(const CalendarConfig& config)
    {
        std::string errors;
        const auto add = [&errors](std::string sentence)
        {
            errors += errors.empty() ? "" : " ";
            errors += sentence;
        };
        if (config.StartYear < 1 || config.StartYear > 9999)
            add(std::format("The start year {} is outside 1..9999.", config.StartYear));
        if (config.StartMonth < 1 || config.StartMonth > 12 || config.StartDay < 1 ||
            config.StartDay > Calendar::DaysInMonth(config.StartYear, config.StartMonth))
        {
            add(std::format("The start date {}-{}-{} does not exist.", config.StartYear, config.StartMonth, config.StartDay));
        }
        if (config.TickSeconds == 0 || kSecondsPerDay % config.TickSeconds != 0)
            add(std::format("A tick of {} s does not divide a day of 86400 s.", config.TickSeconds));
        // Season dates are checked against a leap year, so February 29 is allowed
        // (in other years that day simply never comes).
        if (config.SkiSeasonOpenMonth < 1 || config.SkiSeasonOpenMonth > 12 || config.SkiSeasonOpenDay < 1 ||
            config.SkiSeasonOpenDay > Calendar::DaysInMonth(2000, config.SkiSeasonOpenMonth))
        {
            add(std::format("The ski season opening {}-{} is not a date.", config.SkiSeasonOpenMonth, config.SkiSeasonOpenDay));
        }
        if (config.SkiSeasonCloseMonth < 1 || config.SkiSeasonCloseMonth > 12 || config.SkiSeasonCloseDay < 1 ||
            config.SkiSeasonCloseDay > Calendar::DaysInMonth(2000, config.SkiSeasonCloseMonth))
        {
            add(std::format("The ski season closing {}-{} is not a date.", config.SkiSeasonCloseMonth, config.SkiSeasonCloseDay));
        }
        if (config.SkiSeasonOpenMonth == config.SkiSeasonCloseMonth && config.SkiSeasonOpenDay == config.SkiSeasonCloseDay)
            add("The ski season opens and closes on the same day.");
        // Strictly inside the day: an opening or closing at midnight would share an
        // instant with the day boundary and make their order a matter of convention.
        if (config.LiftsOpenSecond == 0 || config.LiftsCloseSecond >= kSecondsPerDay || config.LiftsOpenSecond >= config.LiftsCloseSecond)
        {
            add(std::format("The lifts must open after midnight and close later the same day, before midnight; {} s to {} s does not.",
                            config.LiftsOpenSecond, config.LiftsCloseSecond));
        }
        return errors;
    }
} // namespace Kestrel
