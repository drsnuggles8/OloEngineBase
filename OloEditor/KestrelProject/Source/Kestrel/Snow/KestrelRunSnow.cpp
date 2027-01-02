#include "OloEnginePCH.h"

#include "Kestrel/Snow/KestrelRunSnow.h"

#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Weather/KestrelWeather.h"

#include <algorithm>
#include <cmath>

namespace Kestrel::Snow
{
    using namespace OloEngine;

    namespace
    {
        // The estimate counts whole days with one average column. The warmth that turns a day's snow to rain, and the melt of a warm day
        // are set so that its answer lies in the middle of 131 simulated winters
        // (OloEditor/KestrelProject/docs/validation/first-winter.md).
        constexpr f32 kAllSnowC = -4.0f;
        constexpr f32 kAllRainC = 5.0f;
        constexpr f32 kMeltFromC = -6.0f; // the noon sun melts snow on a day that is cold on average
        constexpr f32 kMeltMmPerDegree = 0.35f;
        constexpr i32 kHorizonDays = 366;

        struct UsualDay
        {
            f32 TemperatureC;
            f32 PrecipitationMm;
        };

        // The average weather of a date: each month's mean stands for its middle.
        UsualDay UsualOn(const Climate::RegionalNormals& normals, f32 altitude, const CalendarDate& date)
        {
            const f32 days = static_cast<f32>(Calendar::DaysInMonth(date.Year, date.Month));
            const f32 offset = (static_cast<f32>(date.Day) - 0.5f) / days - 0.5f;
            const u32 month = date.Month - 1;
            const u32 other = offset < 0.0f ? (month + 11) % 12 : (month + 1) % 12;
            const f32 blend = std::abs(offset);
            const f32 span = normals.Summit.AltitudeMetres - normals.Valley.AltitudeMetres;
            const f32 height = span > 0.0f ? std::clamp((altitude - normals.Valley.AltitudeMetres) / span, -0.5f, 1.5f) : 0.0f;
            const auto at = [&](u32 index)
            {
                const auto& low = normals.Valley.Months[index];
                const auto& high = normals.Summit.Months[index];
                return UsualDay{ std::lerp(low.MeanTemperatureC, high.MeanTemperatureC, height),
                                 std::max(0.0f, std::lerp(low.PrecipitationMm, high.PrecipitationMm, height)) / 30.4f };
            };
            const auto a = at(month);
            const auto b = at(other);
            return { std::lerp(a.TemperatureC, b.TemperatureC, blend),
                     std::lerp(a.PrecipitationMm, b.PrecipitationMm, blend) * Weather::PrecipitationScale(altitude, normals.Summit.AltitudeMetres) };
        }
    } // namespace

    RunNeed NeedOf(const ContentDatabase* content, std::string_view pisteRule)
    {
        const auto* rule = content ? content->Find(pisteRule) : nullptr;
        if (!rule || rule->Type.ToView() != Content::kPisteRule)
            return {};
        const auto open = static_cast<i32>(rule->GetInteger("OpenSnowCm").value_or(RunNeed{}.OpenMm / 10)) * 10;
        const auto close = static_cast<i32>(rule->GetInteger("CloseSnowCm").value_or(RunNeed{}.CloseMm / 10)) * 10;
        // A rule that closes above the depth it opens at would never settle.
        return { open, std::min(open, close) };
    }

    RunCover Judge(RunCover before, i32 thinnestMm, const RunNeed& need, bool beforeOpening)
    {
        const bool enough = thinnestMm >= std::max(need.OpenMm, kBareRunMm);
        if (before != RunCover::Open)
            return enough ? RunCover::Open : RunCover::Thin;
        const bool bare = thinnestMm < kBareRunMm;
        return bare || (beforeOpening && thinnestMm < need.CloseMm) ? RunCover::Thin : RunCover::Open;
    }

    std::optional<i32> UsualDaysUntil(const Climate::RegionalNormals& normals, f32 altitudeMetres, const Snowpack::Column& now,
                                      const RunNeed& need, const CalendarDate& today, const CalendarConfig& config)
    {
        const f32 target = static_cast<f32>(need.OpenMm * kPackedDensity) / 1000.0f; // mm of water
        // Loose snow settles: count the water it holds, not its depth today.
        f32 water = static_cast<f32>(now.Mass()) / 1000.0f;
        CalendarConfig from = config;
        from.StartYear = today.Year;
        from.StartMonth = today.Month;
        from.StartDay = today.Day;
        // Before the season opens the search passes through closed days; once it has
        // run through an open one, the next closed day ends it.
        bool season = false;
        for (i32 ahead = 1; ahead <= kHorizonDays; ++ahead)
        {
            const auto date = Calendar::DateOf(static_cast<u64>(ahead) * kSecondsPerDay, from);
            const bool open = Calendar::IsSkiSeasonDay(date.Month, date.Day, config);
            if (season && !open)
                return std::nullopt;
            season |= open;
            const auto day = UsualOn(normals, altitudeMetres, date);
            const f32 share = std::clamp((kAllRainC - day.TemperatureC) / (kAllRainC - kAllSnowC), 0.0f, 1.0f);
            const f32 melt = kMeltMmPerDegree * std::max(0.0f, day.TemperatureC - kMeltFromC);
            water = std::max(0.0f, water + day.PrecipitationMm * share - melt);
            if (water >= target)
                return ahead;
        }
        return std::nullopt;
    }
} // namespace Kestrel::Snow
