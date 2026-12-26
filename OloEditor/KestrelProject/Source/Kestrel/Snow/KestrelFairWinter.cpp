#include "OloEnginePCH.h"

#include "Kestrel/Snow/KestrelFairWinter.h"

#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Snow/KestrelRunSnow.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Weather/KestrelWeather.h"

#include <algorithm>

namespace Kestrel::Snow
{
    using namespace OloEngine;

    RunWinter PreviewFirstWinter(const Climate::RegionalNormals& normals, u64 seed, f32 altitudeMetres, const RunNeed& need)
    {
        CalendarConfig config = kNewGameCalendar;
        config.StartMonth = kNewGameSnowFromMonth; // as SimulateAutumn does
        KestrelRng rng = Simulation::SeedDomain(seed, RngDomain::Weather);
        Climate::Day today{};
        Snowpack::Column snow;
        RunWinter winter;
        RunCover cover = RunCover::Thin;
        i32 seasonDay = 0;
        for (u64 day = 0;; ++day)
        {
            const auto date = Calendar::DateOf(day * kSecondsPerDay, config);
            const bool season = Calendar::IsSkiSeasonDay(date.Month, date.Day, config);
            if (seasonDay > 0 && !season)
                return winter;
            // The run is measured before the lifts open, so by the night's snow.
            if (season)
            {
                cover = Judge(cover, PackedMm(snow), need, true);
                if (cover == RunCover::Open)
                {
                    if (!winter.OpensAfter)
                        winter.OpensAfter = seasonDay;
                    ++winter.OpenDays;
                }
                ++seasonDay;
            }
            const u32 month = date.Month - 1;
            today = Climate::GenerateDay(normals, month, Calendar::DaysInMonth(date.Year, date.Month), day == 0 ? nullptr : &today, date.Day != 1,
                                         date.Day == 1 && date.Month == Weather::kClimateYearStartMonth, Weather::DrawDay(rng));
            const auto site = Weather::PrepareSiteDay(today, normals, month, altitudeMetres, {}, glm::vec2(0.0f));
            for (u32 hour = 0; hour < 24; ++hour)
            {
                const auto sky = Climate::PrepareHour(hour, { .DayOfYear = static_cast<i32>(std::min(date.DayOfYear, 365u)), .LatitudeDegrees = 47.36f });
                (void)Snowpack::AdvanceHour(snow, ForcingOf(Climate::SampleHour(today, sky, site), altitudeMetres), kAlpine);
            }
        }
    }

    bool IsGoodFirstWinter(const Climate::RegionalNormals& normals, u64 seed, f32 altitudeMetres, const RunNeed& need)
    {
        const auto opening = PreviewFirstWinter(normals, seed, altitudeMetres, { need.OpenMm * kOpeningDayReservePercent / 100, need.CloseMm * kOpeningDayReservePercent / 100 });
        if (opening.OpensAfter != 0)
            return false;
        const auto winter = PreviewFirstWinter(normals, seed, altitudeMetres, { need.OpenMm * kGoodWinterReserve, need.CloseMm * kGoodWinterReserve });
        return winter.OpensAfter && *winter.OpensAfter <= kGoodWinterOpensAfter && winter.OpenDays >= kGoodWinterOpenDays;
    }
} // namespace Kestrel::Snow
