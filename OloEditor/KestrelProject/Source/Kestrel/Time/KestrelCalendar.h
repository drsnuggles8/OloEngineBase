#pragma once

// KESTREL's calendar (issue #1842, T-01, AUD-02): one continuous Gregorian
// calendar, counted in whole simulated seconds from the world's start date. Pure
// integer arithmetic, so a date, a season or an operating phase is the same on
// every compiler and platform.
//
// What the calendar knows besides the date:
//   - the meteorological season (winter = December to February, Northern
//     hemisphere: the slice is an Alpine mountain);
//   - the ski season, from its opening date up to (not including) its closing
//     date, which may wrap the new year; outside it is the off-season;
//   - the operating day: lifts open from LiftsOpenSecond up to LiftsCloseSecond
//     on every ski-season day. The rest of a ski-season day is night.
//
// The dates and hours are tunables (T-01, EXP-01): defaults, not decisions. The
// written contract is OloEditor/KestrelProject/docs/validation/simulation-clock.md.

#include "OloEngine/Core/Base.h"

#include <string>

namespace Kestrel
{
    inline constexpr u64 kSecondsPerDay = 86'400;

    // The rules of the calendar. Everything here changes outcomes, so it is part of
    // the state digest and of every save.
    struct CalendarConfig
    {
        // The world's first instant: 00:00 on this date is simulated second 0.
        i32 StartYear = 1950;
        u32 StartMonth = 1;
        u32 StartDay = 1;
        // The simulation tick (T-01): the grid every simulated instant lies on.
        // Divides a day, so every midnight is on the grid.
        u32 TickSeconds = 60;
        // First day of the ski season, and first day after it.
        u32 SkiSeasonOpenMonth = 12;
        u32 SkiSeasonOpenDay = 15;
        u32 SkiSeasonCloseMonth = 4;
        u32 SkiSeasonCloseDay = 15;
        // Second of the day the lifts open, and the second they close.
        u32 LiftsOpenSecond = 8 * 3600 + 30 * 60;
        u32 LiftsCloseSecond = 16 * 3600 + 30 * 60;

        [[nodiscard]] bool operator==(const CalendarConfig&) const = default;
    };

    // Whether `config` is usable: cheap, no allocation, for every step.
    [[nodiscard]] bool IsCalendarConfigUsable(const CalendarConfig& config) noexcept;
    // Empty when `config` is usable; otherwise every rule it breaks, one sentence
    // each. Formats: call it to report, not to check.
    [[nodiscard]] std::string ValidateCalendarConfig(const CalendarConfig& config);

    enum class Season : u8
    {
        Winter,
        Spring,
        Summer,
        Autumn,
    };

    // The three phases every simulated second is in exactly one of.
    enum class OperatingPhase : u8
    {
        LiftsOpen, // ski season, within the operating day
        Night,     // ski season, outside the operating day
        OffSeason, // outside the ski season
    };

    struct CalendarDate
    {
        i32 Year = 0;
        u32 Month = 0;       // 1..12
        u32 Day = 0;         // 1..31
        u32 DayOfYear = 0;   // 1..366
        u32 SecondOfDay = 0; // 0..86399

        [[nodiscard]] bool operator==(const CalendarDate&) const = default;
    };

    // Seconds spent in each operating phase over an interval.
    struct PhaseSeconds
    {
        u64 LiftsOpen = 0;
        u64 Night = 0;
        u64 OffSeason = 0;

        [[nodiscard]] u64 Total() const noexcept
        {
            return LiftsOpen + Night + OffSeason;
        }
        PhaseSeconds& operator+=(const PhaseSeconds& other) noexcept
        {
            LiftsOpen += other.LiftsOpen;
            Night += other.Night;
            OffSeason += other.OffSeason;
            return *this;
        }
        [[nodiscard]] bool operator==(const PhaseSeconds&) const = default;
    };

    namespace Calendar
    {
        [[nodiscard]] bool IsLeapYear(i32 year) noexcept;
        [[nodiscard]] u32 DaysInMonth(i32 year, u32 month) noexcept;

        // Days from 1970-01-01 to the date (negative before it), proleptic Gregorian.
        [[nodiscard]] i64 DaysFromCivil(i32 year, u32 month, u32 day) noexcept;

        [[nodiscard]] CalendarDate DateOf(u64 simSeconds, const CalendarConfig& config) noexcept;

        // The simulated second of 00:00 on the date plus `secondOfDay`. A date before
        // the start date answers 0, the earliest instant there is.
        [[nodiscard]] u64 SecondsOf(i32 year, u32 month, u32 day, u32 secondOfDay, const CalendarConfig& config) noexcept;

        [[nodiscard]] Season SeasonOf(u32 month) noexcept;
        [[nodiscard]] bool IsSkiSeasonDay(u32 month, u32 day, const CalendarConfig& config) noexcept;
        [[nodiscard]] OperatingPhase PhaseAt(u64 simSeconds, const CalendarConfig& config) noexcept;

        // Exactly how many seconds of [from, to) fall in each phase. Walks whole days,
        // so the cost is the number of days the interval touches.
        [[nodiscard]] PhaseSeconds PhaseSecondsBetween(u64 from, u64 to, const CalendarConfig& config) noexcept;

        // The first instant on the tick grid at or after `simSeconds` (saturating).
        [[nodiscard]] u64 CeilToTick(u64 simSeconds, const CalendarConfig& config) noexcept;

        [[nodiscard]] const char* SeasonName(Season season) noexcept;
        [[nodiscard]] const char* PhaseName(OperatingPhase phase) noexcept;
    } // namespace Calendar
} // namespace Kestrel
