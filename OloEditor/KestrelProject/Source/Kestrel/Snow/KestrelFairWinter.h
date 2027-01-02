#pragma once

// The first winter of a new game is a good one (#2169, the owner's decision of
// 2026-12-23): the first run opens in reasonable time and stays open for most of the
// season. The winters after it are left to chance.
//
// The rule is tested on the seed itself before the game starts: the seed's own weather
// falls on one column of level ground at the start area's altitude. That is the
// simulation's weather and snowpack without the mountain around it, quick enough to
// test many seeds while a menu page opens.

#include "Kestrel/Time/KestrelCalendar.h"

#include "OloEngine/Atmosphere/Climate.h"

#include <optional>

namespace Kestrel::Snow
{
    struct RunNeed;

    // What a new sandbox starts from, as KestrelStart.olo authors it.
    inline constexpr CalendarConfig kNewGameCalendar{ .StartYear = 1950, .StartMonth = 11, .StartDay = 1 };
    inline constexpr u32 kNewGameSnowFromMonth = 10;

    struct RunWinter
    {
        // Days after the season's opening date on which the run first opens; nothing
        // if it never does.
        std::optional<i32> OpensAfter;
        i32 OpenDays = 0; // of the season
    };

    // The first season of world `seed` for a blue run at this altitude.
    [[nodiscard]] RunWinter PreviewFirstWinter(const OloEngine::Climate::RegionalNormals& normals, u64 seed, f32 altitudeMetres, const RunNeed& need);

    // The rule: a run that needed twice the snow would be open by New Year and for 80 days
    // of the season. The column knows no wind, sun slope or skiers, hence twice. About three
    // seeds in ten pass; in the full simulation of 77 of them the first run opened by
    // 26 December (OloEditor/KestrelProject/docs/validation/first-winter.md).
    inline constexpr i32 kGoodWinterReserve = 2;
    inline constexpr i32 kGoodWinterOpensAfter = 17;
    inline constexpr i32 kGoodWinterOpenDays = 80;
    // And the first run is open on the season's first morning (the owner, 2026-12-25), with half as much snow again as
    // it needs: with a quarter two of some seventy accepted winters opened it late. About one seed in four passes
    // both. It is a promise about a blue run at the start area's altitude, not about every run.
    inline constexpr i32 kOpeningDayReservePercent = 150;
    [[nodiscard]] bool IsGoodFirstWinter(const OloEngine::Climate::RegionalNormals& normals, u64 seed, f32 altitudeMetres, const RunNeed& need);
} // namespace Kestrel::Snow
