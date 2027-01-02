#pragma once

#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"

#include <optional>
#include <string>
#include <string_view>

namespace Kestrel
{
    struct CalendarConfig;
}

namespace Kestrel
{
    struct KestrelConstructionComponent;
}

namespace Kestrel::Construction
{
    struct Record;
}

namespace Kestrel::Weather
{
    struct MicroclimateGrid;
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

    // What came of a service's last shift or hour, one short sentence: why, where it did nothing.
    [[nodiscard]] std::string_view Describe(Outcome outcome);
    // Why the snow keeps a run closed, one short sentence; empty for one with enough. `openMm` is
    // RunNeed::OpenMm.
    [[nodiscard]] std::string DescribeCover(RunCover cover, i32 snowMm, i32 openMm);
    // When such a run opens (Operation::OpensInDays, from `today` on). It names a time of the year, not a
    // number of days: a message keeps the words it began with.
    [[nodiscard]] std::string DescribeOpening(i32 days, const CalendarDate& today);
    // Whether the player can build snow guns: only then is making snow advice.
    [[nodiscard]] bool HasGunResearch(const OloEngine::Scene& scene);
    // The service of a construction record as Kestrel.SnowOperations publishes it: a piste's last
    // shift, a building's state now. Empty for a record that is none.
    [[nodiscard]] std::optional<Operation> OperationOf(const Field& field, const Construction::Record& record);

    [[nodiscard]] i32 OutputPermille(f32 wetBulbC);
    // What the crews are busy with in the night before Groom, as things stand now: how many crews, and on which
    // pistes (construction records). The operations still tell of the morning before. Nothing is changed.
    struct NightWork
    {
        i32 Crews = 0;
        OloEngine::TArray<u64> Pistes;
    };
    [[nodiscard]] NightWork WorkTonight(const OloEngine::Scene& scene);
    void Groom(OloEngine::Scene& scene, Field& field, const CalendarConfig& config, u64 close);
    void OperateHour(OloEngine::Scene& scene, Field& field, const KestrelWeatherComponent& weather,
                     const GeoReference::Frame& geo, const CalendarDate& date, u32 hour);
    // The track of every running surface lift: its operator treads it firm before the lifts open, and a
    // new lift's at once. `running`: the lifts are open to guests. New snow at night buries it until the morning.
    void TreadTracks(Field& field, const KestrelConstructionComponent& site, const Weather::MicroclimateGrid& terrain, bool running);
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
