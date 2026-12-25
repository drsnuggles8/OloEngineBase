#pragma once

// Runs need snow (#2169, the owner's decision of 2026-12-22): a run whose thinnest
// place has too little snow closes by itself, says why, says when the usual weather
// may open it, and opens again by itself.

#include "Kestrel/Snow/KestrelSnowpackComponent.h"

#include <optional>

namespace OloEngine
{
    class ContentDatabase;
    class Scene;
} // namespace OloEngine

namespace Kestrel
{
    struct CalendarConfig;
    struct CalendarDate;
} // namespace Kestrel

namespace Kestrel::Snow
{
    // The snow a run needs at its thinnest place, from its PisteRule. It closes below
    // CloseMm and opens again only at OpenMm, so a run at the limit does not change
    // every hour.
    struct RunNeed
    {
        i32 OpenMm = 300;
        i32 CloseMm = 150;
        auto operator==(const RunNeed&) const -> bool = default;
    };

    // A run this thin closes at any hour. Skiing cannot wear through it before the
    // next hourly measurement, so nobody skis on grass.
    inline constexpr i32 kBareRunMm = 30;

    // The snow of a run as packed snow, millimetres. Snow settles and is packed without
    // becoming less, so the depth of today would close a run one day after fresh snow
    // opened it.
    [[nodiscard]] constexpr i32 PackedMm(const OloEngine::Snowpack::Column& snow)
    {
        return (snow.Fresh + snow.Old) / kPackedDensity;
    }

    // `pisteRule` is the advertised rating. An unknown one has the default need.
    [[nodiscard]] RunNeed NeedOf(const OloEngine::ContentDatabase* content, std::string_view pisteRule);

    // The decision of one measurement. `beforeOpening`: nobody is on the mountain, the
    // only time a run that is thin but not bare closes. It opens at any hour.
    [[nodiscard]] RunCover Judge(RunCover before, i32 thinnestMm, const RunNeed& need, bool beforeOpening);

    // Days until a column at this altitude holds `need` in the region's average
    // weather, 1 or more; nothing if that is not before the season ends. Draws from no
    // random stream: it is what the season is usually like, never what will happen.
    [[nodiscard]] std::optional<i32> UsualDaysUntil(const OloEngine::Climate::RegionalNormals& normals, f32 altitudeMetres,
                                                    const OloEngine::Snowpack::Column& now, const RunNeed& need,
                                                    const CalendarDate& today, const CalendarConfig& config);

    // Raised on ClockEventClass::Alert when a run gets its snow while the lifts are open and no other
    // run is open. Guests ski on it once the patrol has swept it, where there is one. Its payload is the run's construction object.
    inline constexpr u32 kFirstRunOpenAlertCode = 2169;
    // A run the player has opened that also has its snow, the first by construction ID; 0 without one.
    [[nodiscard]] u64 AnyOpenRun(const OloEngine::Scene& scene);

    // Whether the construction object is a run that is closed, or not yet measured,
    // for want of snow. Never on a flat fixture without a snow field.
    [[nodiscard]] bool IsRunClosedForSnow(const OloEngine::Scene& scene, u64 constructionObject);
    // Changes whenever a run opens or closes for snow.
    [[nodiscard]] u64 RunCoverKey(const OloEngine::Scene& scene);
} // namespace Kestrel::Snow
