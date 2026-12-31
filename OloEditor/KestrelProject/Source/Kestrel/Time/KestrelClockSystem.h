#pragma once

// The simulation clock in a scene (issue #1842): the KestrelClockComponent, the
// two systems that move it and show it, the player's two commands, the state view
// the HUD reads, and the save-game block. The clock itself is KestrelClock.h.
//
// One engine step of the Kestrel.Clock system:
//
//   real time of the step (Timestep)  x  the speed's rate  ->  simulated time owed
//   owed time, whole ticks of it      ->  Clock::Advance (bounded by the step's
//                                          instant and wall-clock budgets)
//
// The engine supplies the step and nothing else (T-11): the engine's fixed
// physics step and frame rate decide how often the clock is asked, never what
// happens at a simulated instant. When the budgets stop an advance short at a
// speed, the clock is saturated: it reports the rate it achieved, logs it, and
// lets go of the real time it could not keep up with. It never skips an instant
// or an event.

#include "Kestrel/Time/KestrelClock.h"

#include "OloEngine/Core/Base.h"

#include <functional>
#include <span>
#include <string>
#include <string_view>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel
{
    struct KestrelClockComponent;
    enum class RngDomain : u8;

    namespace Clock
    {
        struct SceneListener
        {
            std::string_view Name;
            std::span<const std::string_view> Writes;
            std::span<const RngDomain> RngDomains;
            // The ledger's atomic month close gates delivery of the boundary.
            bool (*CloseMonth)(OloEngine::Scene&, const CalendarConfig&, u64 boundaryTime) = nullptr;
            void (*Prepare)(OloEngine::Scene&, const CalendarConfig&, const ClockState&) = nullptr;
            u64 (*NextTick)(const OloEngine::Scene&, const CalendarConfig&, const ClockState&, u64 from) = nullptr;
            void (*Tick)(OloEngine::Scene&, const CalendarConfig&, ClockState&, u64 start, u32 seconds) = nullptr;
            void (*Event)(OloEngine::Scene&, const CalendarConfig&, ClockState&, const ClockEvent&) = nullptr;
        };

        // The declared order is the order in which listeners observe a tick or
        // event. The same registry supplies the scheduler's write channels.
        [[nodiscard]] std::span<const SceneListener> ListenerRegistry();

        class SceneListeners final : public ClockListener
        {
          public:
            SceneListeners(OloEngine::Scene& scene, const CalendarConfig& config, std::span<const SceneListener> listeners);
            void Prepare(const ClockState& state) const;
            [[nodiscard]] bool TryCloseMonth(u64 boundaryTime) override;
            [[nodiscard]] u64 NextElementaryTick(const ClockState& state, u64 from) const override;
            void OnTick(ClockState& state, u64 tickStart, u32 tickSeconds) override;
            void OnEvent(ClockState& state, const ClockEvent& event) override;

          private:
            OloEngine::Scene& m_Scene;
            const CalendarConfig& m_Config;
            std::span<const SceneListener> m_Listeners;
        };

        // Read-only observer called after each simulated tick [start, start + seconds).
        // Observers must not mutate simulation state. AddTickObserver returns the handle
        // RemoveTickObserver takes.
        using TickObserver = std::function<void(const OloEngine::Scene& scene, const CalendarConfig& config, u64 start, u32 seconds)>;
        [[nodiscard]] u64 AddTickObserver(const OloEngine::Scene& scene, TickObserver observer);
        void RemoveTickObserver(u64 handle);

        // Scheduler systems and channels.
        inline constexpr std::string_view kClockSystem = "Kestrel.Clock";
        inline constexpr std::string_view kClockChannel = "Kestrel.Clock";
        inline constexpr std::string_view kPresentationSystem = "Kestrel.ClockPresentation";
        inline constexpr std::string_view kPresentationChannel = "Kestrel.ClockPresentation";

        // Commands.
        inline constexpr std::string_view kSetSpeedCommand = "Kestrel.SetSimulationSpeed";
        inline constexpr std::string_view kAdvanceToCommand = "Kestrel.AdvanceTo";

        inline constexpr u32 kMaxSpeed = 5;
        // Below speed 1, to watch people and lifts at the pace of life (#2182, owner
        // decision of 2026-12-22): a simulated second takes a real one. That is what the
        // word means, so its rate is no tunable. Its number is an ID, not an order: the
        // numbered speeds keep theirs. A player's speed only; an advance and a host's
        // drive run at 1 to kMaxSpeed.
        inline constexpr u32 kWatchSpeed = kMaxSpeed + 1;
        inline constexpr u32 kWatchRate = 1;

        // The events a speed can stop for: the end of the ski season, where the HUD shows how it
        // went (#2179).
        inline constexpr u32 kSpeedStops = ClockEventBit(ClockEventClass::SkiSeasonClose);

        // Whether the player can choose it: paused, 1 to kMaxSpeed, or the watch speed.
        [[nodiscard]] constexpr bool IsPlayerSpeed(u32 speed) noexcept
        {
            return speed <= kMaxSpeed || speed == kWatchSpeed;
        }

        // State view: one row.
        inline constexpr std::string_view kView = "Kestrel.Clock";
        inline constexpr std::string_view kViewNow = "Now";                           // u64 simulated seconds
        inline constexpr std::string_view kViewYear = "Year";                         // i32
        inline constexpr std::string_view kViewMonth = "Month";                       // u32 1..12
        inline constexpr std::string_view kViewDay = "Day";                           // u32 1..31
        inline constexpr std::string_view kViewDayOfYear = "DayOfYear";               // u32 1..366
        inline constexpr std::string_view kViewSecondOfDay = "SecondOfDay";           // u32
        inline constexpr std::string_view kViewSeason = "Season";                     // u32 Season
        inline constexpr std::string_view kViewPhase = "Phase";                       // u32 OperatingPhase
        inline constexpr std::string_view kViewSpeed = "Speed";                       // u32 0..5 or kWatchSpeed, the player's speed
        inline constexpr std::string_view kViewLastRunningSpeed = "LastRunningSpeed"; // the same
        inline constexpr std::string_view kViewMaxSpeed = "MaxSpeed";                 // u32, the highest numbered speed
        inline constexpr std::string_view kViewAdvancing = "Advancing";               // u32 0/1
        inline constexpr std::string_view kViewAdvanceSpeed = "AdvanceSpeed";         // u32; 0 = as fast as possible
        inline constexpr std::string_view kViewAdvanceTarget = "AdvanceTarget";       // u64; max = none
        inline constexpr std::string_view kViewAdvanceStopMask = "AdvanceStopMask";   // u32
        inline constexpr std::string_view kViewDefaultStopMask = "DefaultStopMask";   // u32
        inline constexpr std::string_view kViewStopReason = "StopReason";             // u32 ClockStopReason
        inline constexpr std::string_view kViewStopClass = "StopClass";               // u32 ClockEventClass
        inline constexpr std::string_view kViewStopCode = "StopCode";                 // u32
        inline constexpr std::string_view kViewStopAt = "StopAt";                     // u64
        inline constexpr std::string_view kViewStopDue = "StopDue";                   // u64; the stopping event's due second
        inline constexpr std::string_view kViewTargetRate = "TargetRate";             // f32; 0 = as fast as possible
        inline constexpr std::string_view kViewAchievedRate = "AchievedRate";         // f32 simulated s per real s
        inline constexpr std::string_view kViewSaturated = "Saturated";               // u32 0/1
        inline constexpr std::string_view kViewTickSeconds = "TickSeconds";           // u32
        // The calendar's origin: 00:00 on this date is simulated second 0. With it a
        // reader turns any simulated second into a date, and back (Calendar::SecondsOf).
        inline constexpr std::string_view kViewStartYear = "StartYear";             // i32
        inline constexpr std::string_view kViewStartMonth = "StartMonth";           // u32
        inline constexpr std::string_view kViewStartDay = "StartDay";               // u32
        inline constexpr std::string_view kViewLiftsOpenSecond = "LiftsOpenSecond"; // u32 second of the day
        // The first day of the ski season and the first day after it, of every year.
        inline constexpr std::string_view kViewSeasonOpenMonth = "SeasonOpenMonth";   // u32
        inline constexpr std::string_view kViewSeasonOpenDay = "SeasonOpenDay";       // u32
        inline constexpr std::string_view kViewSeasonCloseMonth = "SeasonCloseMonth"; // u32
        inline constexpr std::string_view kViewSeasonCloseDay = "SeasonCloseDay";     // u32

        // A save holds at most this many queued events; more is a malformed save.
        inline constexpr u32 kMaxSavedEvents = 1u << 24u;

        // The scene's clock, or null when it has none: with more than one, the one on
        // the entity with the lowest id, as for the simulation component.
        [[nodiscard]] KestrelClockComponent* Find(OloEngine::Scene& scene);
        [[nodiscard]] const KestrelClockComponent* Find(const OloEngine::Scene& scene);

        // Find, adding the clock to the simulation entity when the scene has none.
        // Game thread, outside any parallel system.
        KestrelClockComponent& Ensure(OloEngine::Scene& scene);

        // The calendar the component's authored fields describe, unchecked (check it
        // with IsCalendarConfigUsable).
        [[nodiscard]] CalendarConfig ConfigOf(const KestrelClockComponent& clock);
        // The same, with every reason it is not usable in `errors` (empty when it is).
        [[nodiscard]] CalendarConfig ConfigOf(const KestrelClockComponent& clock, std::string& errors);

        // Simulated seconds per real second at `speed` (1..5 or kWatchSpeed); 0 for speed 0.
        [[nodiscard]] u64 RateOf(const KestrelClockComponent& clock, u32 speed) noexcept;

        // Whether the world is shown at the watch speed: it runs at it, or it was
        // paused out of it (LastRunningSpeed), so a pause and a save of it show the same.
        [[nodiscard]] bool IsWatching(const KestrelClockComponent& clock) noexcept;
        // Whether a tick takes so long on screen that nobody may be seen to wait for its end
        // (LookAhead): five real seconds or more, at the watch speed and at speed 1 (#2283).
        // Paused, as at the speed it was paused out of.
        [[nodiscard]] bool LooksAhead(const KestrelClockComponent& clock) noexcept;

        // The scene's simulated second now (0 for a scene without a clock yet: its
        // first step gives it one at second 0).
        [[nodiscard]] u64 Now(const OloEngine::Scene& scene);
    } // namespace Clock

    // Payload of Kestrel.SetSimulationSpeed: 0 pauses, 1..5 and kWatchSpeed run. Choosing a speed
    // ends an advance-to-target in progress (reported as Cancelled). StopMask: what the clock stops
    // for at that speed, of Clock::kSpeedStops. The game always asks for it; a lab or a trace that
    // names none runs on.
    // Borrowed 1 is for a mode that runs the mountain for a while and then gives the speed back
    // (picture mode, #2183): the speed a pause resumes at (LastRunningSpeed) stays the player's.
    struct SetSimulationSpeedCommand
    {
        u32 Speed = 0;
        u32 StopMask = 0;
        u32 Borrowed = 0;
    };
    static_assert(sizeof(SetSimulationSpeedCommand) == 12);

    // Payload of Kestrel.AdvanceTo: run until the first instant at or after Target
    // (0 = no date), or until an event whose class is in StopMask is delivered
    // (ClockEventBit), whichever comes first; then pause and report why. Speed is
    // the speed it runs at, 0 = as fast as the step budgets allow. At least one of
    // Target and StopMask must be set.
    struct AdvanceToCommand
    {
        u64 Target = 0;
        u32 StopMask = 0;
        u32 Speed = 0;
    };
    static_assert(sizeof(AdvanceToCommand) == 16);

    // Adds the two systems, the two commands, the state view and the clock's
    // save-game behaviour. The component itself is registered by the generated code.
    void RegisterClock(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel
