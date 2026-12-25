#pragma once

#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"

namespace Kestrel
{
    struct CalendarConfig;
}

namespace Kestrel::Snow
{
    inline constexpr std::string_view kSetGrooming = "Kestrel.SetGrooming";
    inline constexpr std::string_view kOperationsView = "Kestrel.SnowOperations";

    struct GroomingCommand
    {
        u64 Id;
        Priority Order;
        u32 Reserved = 0;
    };
    static_assert(sizeof(GroomingCommand) == 16);

    [[nodiscard]] i32 OutputPermille(f32 wetBulbC);
    void Groom(OloEngine::Scene& scene, Field& field, const CalendarConfig& config, u64 close);
    void OperateHour(OloEngine::Scene& scene, Field& field, const KestrelWeatherComponent& weather,
                     const GeoReference::Frame& geo, const CalendarDate& date, u32 hour);
    // Measures every run and opens or closes it (KestrelRunSnow.h). `beforeOpening`:
    // the lifts have not opened today and nobody is left from yesterday.
    void SurveyRuns(const OloEngine::Scene& scene, Field& field, const KestrelWeatherComponent& weather,
                    const GeoReference::Frame& geo, const CalendarConfig& config, const CalendarDate& date, bool beforeOpening);
    // Measures at once if a run is new, so one opened while the clock is paused says at
    // once whether it has snow. A command's part: it changes the simulated state.
    void SurveyNewRuns(OloEngine::Scene& scene);
    // After a command that can open a run, when none was open before it: the first one stops an advance that is
    // running, as one that snow opens does (kFirstRunOpenAlertCode). Without an advance nobody waits, and an alert
    // would lie in the queue and stop the next one at its first second.
    void TellAdvanceOfFirstRun(OloEngine::Scene& scene);
    // A run was built or rebuilt since the last survey.
    [[nodiscard]] bool NeedsSurvey(const OloEngine::Scene& scene, const Field& field);
    void RegisterOperations(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::Snow
