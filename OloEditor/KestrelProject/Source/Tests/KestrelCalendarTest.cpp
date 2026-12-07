// KESTREL's calendar (issue #1842): Gregorian dates from simulated seconds, the
// meteorological seasons, the ski season and the operating day, the exact phase
// accruals the clock adds per jump, and the boundaries it delivers as events.
// Each is checked against an independent reference: a day-by-day walk of the
// calendar, or per-second sampling.
//
// OLO_TEST_LAYER: unit

#include "OloEnginePCH.h"

#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClock.h"

#include <gtest/gtest.h>

#include <array>

namespace Kestrel::Tests
{
    namespace
    {
        // A calendar walk that knows nothing of the formulas under test.
        struct WalkDate
        {
            i32 Year;
            u32 Month;
            u32 Day;

            void Next()
            {
                if (++Day > Calendar::DaysInMonth(Year, Month))
                {
                    Day = 1;
                    if (++Month > 12)
                    {
                        Month = 1;
                        ++Year;
                    }
                }
            }
        };

        PhaseSeconds SampleEverySecond(u64 from, u64 to, const CalendarConfig& config)
        {
            PhaseSeconds out;
            for (u64 t = from; t < to; ++t)
            {
                switch (Calendar::PhaseAt(t, config))
                {
                    case OperatingPhase::LiftsOpen:
                        ++out.LiftsOpen;
                        break;
                    case OperatingPhase::Night:
                        ++out.Night;
                        break;
                    case OperatingPhase::OffSeason:
                        ++out.OffSeason;
                        break;
                }
            }
            return out;
        }
    } // namespace

    TEST(KestrelCalendar, EveryDayFrom1950To2100MatchesADayByDayWalk)
    {
        const CalendarConfig config;
        WalkDate walk{ 1950, 1, 1 };
        u32 dayOfYear = 1;
        for (u64 day = 0; walk.Year < 2100; ++day)
        {
            const CalendarDate date = Calendar::DateOf(day * kSecondsPerDay + 12'345, config);
            ASSERT_EQ(date.Year, walk.Year) << "day " << day;
            ASSERT_EQ(date.Month, walk.Month) << "day " << day;
            ASSERT_EQ(date.Day, walk.Day) << "day " << day;
            ASSERT_EQ(date.DayOfYear, dayOfYear) << "day " << day;
            ASSERT_EQ(date.SecondOfDay, 12'345u);
            ASSERT_EQ(Calendar::SecondsOf(walk.Year, walk.Month, walk.Day, 12'345, config), day * kSecondsPerDay + 12'345);
            const i32 year = walk.Year;
            walk.Next();
            dayOfYear = walk.Year == year ? dayOfYear + 1 : 1;
        }
    }

    TEST(KestrelCalendar, LeapYearsFollowTheGregorianRules)
    {
        EXPECT_FALSE(Calendar::IsLeapYear(1950));
        EXPECT_TRUE(Calendar::IsLeapYear(1952));
        EXPECT_FALSE(Calendar::IsLeapYear(1900));
        EXPECT_TRUE(Calendar::IsLeapYear(2000));
        EXPECT_EQ(Calendar::DaysInMonth(1952, 2), 29u);
        EXPECT_EQ(Calendar::DaysInMonth(1950, 2), 28u);

        // Another start date moves the epoch, not the calendar.
        CalendarConfig config;
        config.StartYear = 1952;
        config.StartMonth = 2;
        config.StartDay = 28;
        const CalendarDate leapDay = Calendar::DateOf(kSecondsPerDay, config);
        EXPECT_EQ(leapDay, (CalendarDate{ 1952, 2, 29, 60, 0 }));
        EXPECT_EQ(Calendar::SecondsOf(1952, 1, 1, 0, config), 0u) << "a date before the start is the first instant";
    }

    TEST(KestrelCalendar, SeasonsAndTheSkiSeasonWrapTheNewYear)
    {
        EXPECT_EQ(Calendar::SeasonOf(12), Season::Winter);
        EXPECT_EQ(Calendar::SeasonOf(2), Season::Winter);
        EXPECT_EQ(Calendar::SeasonOf(3), Season::Spring);
        EXPECT_EQ(Calendar::SeasonOf(8), Season::Summer);
        EXPECT_EQ(Calendar::SeasonOf(11), Season::Autumn);

        const CalendarConfig config; // December 15 to April 15
        EXPECT_FALSE(Calendar::IsSkiSeasonDay(12, 14, config));
        EXPECT_TRUE(Calendar::IsSkiSeasonDay(12, 15, config));
        EXPECT_TRUE(Calendar::IsSkiSeasonDay(1, 1, config));
        EXPECT_TRUE(Calendar::IsSkiSeasonDay(4, 14, config));
        EXPECT_FALSE(Calendar::IsSkiSeasonDay(4, 15, config));
        EXPECT_FALSE(Calendar::IsSkiSeasonDay(7, 1, config));

        CalendarConfig southern = config; // a season inside one year
        southern.SkiSeasonOpenMonth = 6;
        southern.SkiSeasonOpenDay = 20;
        southern.SkiSeasonCloseMonth = 10;
        southern.SkiSeasonCloseDay = 1;
        EXPECT_FALSE(Calendar::IsSkiSeasonDay(1, 1, southern));
        EXPECT_TRUE(Calendar::IsSkiSeasonDay(6, 20, southern));
        EXPECT_TRUE(Calendar::IsSkiSeasonDay(9, 30, southern));
        EXPECT_FALSE(Calendar::IsSkiSeasonDay(10, 1, southern));
    }

    // The clock accrues a jump in one call; per-second sampling is the reference.
    // The lift hours are deliberately off any minute so no grid hides an error.
    TEST(KestrelCalendar, PhaseAccrualIsExactAgainstPerSecondSampling)
    {
        CalendarConfig config;
        config.LiftsOpenSecond = 8 * 3600 + 30 * 60 + 7;
        config.LiftsCloseSecond = 16 * 3600 + 29 * 60 + 53;
        const u64 seasonOpen = Calendar::SecondsOf(1950, 12, 15, 0, config);
        const u64 seasonClose = Calendar::SecondsOf(1950, 4, 15, 0, config);
        const std::array<std::pair<u64, u64>, 6> intervals = { {
            { 0, 3 * kSecondsPerDay },                                      // three operating days from the start
            { 5 * kSecondsPerDay + 30'000, 7 * kSecondsPerDay + 70'001 },   // mid-day to mid-night
            { seasonClose - 2 * kSecondsPerDay + 1, seasonClose + 86'399 }, // across the season's close
            { seasonOpen - 40'000, seasonOpen + kSecondsPerDay + 31'000 },  // across its opening
            { 200 * kSecondsPerDay, 201 * kSecondsPerDay },                 // a summer day
            { 9 * kSecondsPerDay + 30'607, 9 * kSecondsPerDay + 30'608 },   // one second, the first lift second
        } };
        for (const auto& [from, to] : intervals)
            EXPECT_EQ(Calendar::PhaseSecondsBetween(from, to, config), SampleEverySecond(from, to, config)) << from << ".." << to;
        EXPECT_EQ(Calendar::PhaseSecondsBetween(10, 10, config).Total(), 0u);
        EXPECT_EQ(Calendar::PhaseSecondsBetween(10, 5, config).Total(), 0u);
    }

    TEST(KestrelCalendar, AYearOfBoundariesDeliversEveryClassTheRightNumberOfTimes)
    {
        const CalendarConfig config; // 1950 starts on January 1 and is not a leap year
        std::array<u32, kClockEventClassCount> counts{};
        const u64 yearEnd = 365 * kSecondsPerDay;
        u64 last = 0;
        for (Clock::Boundary b = Clock::NextCalendarBoundary(0, config); b.Time <= yearEnd; b = Clock::NextCalendarBoundary(b.Time, config))
        {
            ASSERT_GT(b.Time, last);
            last = b.Time;
            ASSERT_EQ(b.Time % config.TickSeconds, 0u) << "every default boundary is on the default grid";
            for (sizet c = 0; c < kClockEventClassCount; ++c)
                counts[c] += (b.Classes >> c) & 1u;
        }
        // January 1 to April 14 is 104 ski-season days, December 15 to 31 is 17.
        constexpr u32 kSkiDays = 104 + 17;
        EXPECT_EQ(counts[static_cast<sizet>(ClockEventClass::Day)], 365u);
        EXPECT_EQ(counts[static_cast<sizet>(ClockEventClass::Month)], 12u);
        EXPECT_EQ(counts[static_cast<sizet>(ClockEventClass::Season)], 4u);
        EXPECT_EQ(counts[static_cast<sizet>(ClockEventClass::Year)], 1u);
        EXPECT_EQ(counts[static_cast<sizet>(ClockEventClass::SkiSeasonClose)], 1u);
        EXPECT_EQ(counts[static_cast<sizet>(ClockEventClass::SkiSeasonOpen)], 1u);
        EXPECT_EQ(counts[static_cast<sizet>(ClockEventClass::LiftsOpen)], kSkiDays);
        EXPECT_EQ(counts[static_cast<sizet>(ClockEventClass::LiftsClose)], kSkiDays);
        EXPECT_EQ(counts[static_cast<sizet>(ClockEventClass::Scheduled)], 0u);

        // The ski season closes at 00:00 on April 15 and opens at 00:00 on December 15.
        const Clock::Boundary close = Clock::NextCalendarBoundary(Calendar::SecondsOf(1950, 4, 14, 80'000, config), config);
        EXPECT_EQ(close.Time, Calendar::SecondsOf(1950, 4, 15, 0, config));
        EXPECT_NE(close.Classes & ClockEventBit(ClockEventClass::SkiSeasonClose), 0u);
        const Clock::Boundary open = Clock::NextCalendarBoundary(Calendar::SecondsOf(1950, 12, 14, 80'000, config), config);
        EXPECT_NE(open.Classes & ClockEventBit(ClockEventClass::SkiSeasonOpen), 0u);
    }

    TEST(KestrelCalendar, AnUnusableCalendarIsRefusedWithEveryReason)
    {
        EXPECT_TRUE(ValidateCalendarConfig({}).empty());

        const auto refused = [](auto&& change, const char* what)
        {
            CalendarConfig config;
            change(config);
            EXPECT_FALSE(ValidateCalendarConfig(config).empty()) << what;
        };
        refused([](CalendarConfig& c)
                { c.StartDay = 30, c.StartMonth = 2; }, "February 30");
        refused([](CalendarConfig& c)
                { c.StartYear = 1951, c.StartMonth = 2, c.StartDay = 29; }, "February 29 in a common year");
        refused([](CalendarConfig& c)
                { c.TickSeconds = 7; }, "a tick that does not divide a day");
        refused([](CalendarConfig& c)
                { c.TickSeconds = 0; }, "no tick");
        refused([](CalendarConfig& c)
                { c.SkiSeasonOpenDay = 31, c.SkiSeasonOpenMonth = 11; }, "November 31");
        refused([](CalendarConfig& c)
                { c.SkiSeasonCloseMonth = 12, c.SkiSeasonCloseDay = 15; }, "a season that opens and closes the same day");
        refused([](CalendarConfig& c)
                { c.LiftsOpenSecond = 0; }, "lifts opening at midnight");
        refused([](CalendarConfig& c)
                { c.LiftsCloseSecond = c.LiftsOpenSecond; }, "lifts closing as they open");
        refused([](CalendarConfig& c)
                { c.LiftsCloseSecond = kSecondsPerDay; }, "lifts closing at midnight");

        CalendarConfig leapSeason;
        leapSeason.SkiSeasonCloseMonth = 2;
        leapSeason.SkiSeasonCloseDay = 29;
        EXPECT_TRUE(ValidateCalendarConfig(leapSeason).empty()) << "February 29 may close a season; in common years it never comes";
    }

    TEST(KestrelCalendar, CeilToTickKeepsInstantsOnTheGrid)
    {
        CalendarConfig config;
        config.TickSeconds = 300;
        EXPECT_EQ(Calendar::CeilToTick(0, config), 0u);
        EXPECT_EQ(Calendar::CeilToTick(1, config), 300u);
        EXPECT_EQ(Calendar::CeilToTick(300, config), 300u);
        EXPECT_EQ(Calendar::CeilToTick(301, config), 600u);
        EXPECT_EQ(Calendar::CeilToTick(Clock::kNever, config), Clock::kNever) << "saturates instead of wrapping";
    }
} // namespace Kestrel::Tests
