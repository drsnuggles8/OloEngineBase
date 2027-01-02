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

    // What the crews pack with: the best that is researched.
    enum class Gear : u8
    {
        None,
        Boots,
        Roller,
        Machine
    };

    // The crews at work: on which piste, how far down it, and with what.
    struct Crew
    {
        u64 Piste = 0;    // construction record
        f32 Share = 0.0f; // of the piste that lies behind them, from its top
        i64 Crews = 1;    // side by side
        Gear With = Gear::None;
    };

    // The crews work in the last hour before the lifts open: at its begin the shift is planned and paid
    // (PlanShift), then they go down one piste after the other, at the speed of what they pack with and done as the
    // lifts open, and pack what they have passed (WorkShift). How far they are follows from the time and the saved
    // plan (Operation::Units), so a save in the middle of it needs nothing more.
    inline constexpr u64 kShiftSeconds = 3600;

    [[nodiscard]] i32 OutputPermille(f32 wetBulbC);
    // They come on the days the lifts run, and nobody is paid in summer.
    [[nodiscard]] bool CrewsWork(u64 at, const CalendarConfig& config);
    // `late`: only what was not there at the begin of the hour, a piste opened since, for one.
    void PlanShift(OloEngine::Scene& scene, Field& field, const CalendarConfig& config, u64 at, bool late);
    // Packs what the crews have passed by `until`, simulated seconds.
    void WorkShift(OloEngine::Scene& scene, Field& field, const CalendarConfig& config, u64 until);
    // A whole shift at once.
    void Groom(OloEngine::Scene& scene, Field& field, const CalendarConfig& config, u64 at);
    // Any piste in the plan of the last shift.
    [[nodiscard]] bool HasShift(const Field& field);
    // Where they are at `now`, with the part of a second the picture shows. Nothing outside their hour.
    [[nodiscard]] std::optional<Crew> CrewAt(const OloEngine::Scene& scene, f64 now);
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
