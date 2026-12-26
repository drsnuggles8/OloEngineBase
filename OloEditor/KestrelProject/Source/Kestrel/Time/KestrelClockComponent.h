#pragma once

#include "Kestrel/Time/KestrelClock.h"

#include "OloEngine/Core/Base.h"
#include "OloEngine/Scene/ComponentReflection.h"

namespace Kestrel
{
    // Why the last advance-to-target ended, as data the HUD shows (#1753).
    enum class ClockStopReason : u8
    {
        None,      // no advance has ended yet
        Target,    // it reached its target instant
        Event,     // an event of a class in its stop mask was delivered
        Cancelled, // the player chose a speed while it ran
        MonthCloseFailed,
    };

    struct ClockStopReport
    {
        ClockStopReason Reason = ClockStopReason::None;
        ClockEventClass EventClass = ClockEventClass::Count; // with Reason == Event
        u16 Reserved = 0;
        u32 Code = 0;          // the event's Kind: the alert code for an Alert
        u64 At = 0;            // the simulated second the advance stopped at
        u64 EventDue = 0;      // with Reason == Event: when that event was due
        u64 EventSequence = 0; // with Reason == Event: its sequence (0 for a calendar event)

        [[nodiscard]] bool operator==(const ClockStopReport&) const = default;
    };

    // How real time becomes simulated time: the player's speed and an
    // advance-to-target in progress. Saved with the game, never digested: none of it
    // changes what happens at a simulated instant (T-04, G-17).
    struct KestrelClockPacing
    {
        bool Initialized = false; // StartSpeed has been applied
        u32 Speed = 0;            // 0 = paused, 1..5, or Clock::kWatchSpeed
        u32 LastRunningSpeed = 0; // 0 until the clock has run at a speed of its own
        // Simulated microseconds owed to the player by real time and not simulated
        // yet: less than one tick, except within one frame.
        u64 OwedMicroseconds = 0;
        bool Advancing = false;
        u32 AdvanceSpeed = 0; // the speed it runs at; 0 = as fast as the budgets allow
        u64 AdvanceTarget = AdvanceRequest::kUnlimited;
        u32 AdvanceStopMask = 0; // of the advance, or of the speed it runs at (Clock::kSpeedStops)
        ClockStopReport LastStop;

        [[nodiscard]] bool operator==(const KestrelClockPacing&) const = default;
    };

    // KestrelClockRate::DrivePace values.
    inline constexpr u8 kDriveOwnPace = 0;
    inline constexpr u8 kDriveFastPace = 1;
    inline constexpr u8 kDriveLevelPace = 2;

    // The achieved rate, measured over windows of one real second (one tick, at a
    // speed whose ticks are further apart) of the real time the engine fed in. Diagnostic: not saved, not digested.
    struct KestrelClockRate
    {
        u64 WindowRealMicroseconds = 0;
        u64 WindowSimulatedSeconds = 0;
        bool WindowSaturated = false;
        // The last complete window.
        u64 LastRealMicroseconds = 0;
        u64 LastSimulatedSeconds = 0;
        u64 LastTargetRate = 0; // simulated seconds per real second asked; 0 = as fast as possible
        bool Saturated = false;
        u32 SaturatedWindows = 0;
        bool ConfigErrorReported = false;
        // The entity whose TimeOfDayComponent the clock paused to drive it (0: none).
        u64 PausedTimeOfDayEntity = 0;
        // Presentation only. The shown sun is behind the calendar's hour and moving
        // toward it at its cap (an as-fast-as-possible advance, a restored save).
        bool SolarHandoff = false;
        // Presentation only. The shown sun stands at the calendar's hour at once instead of running after it:
        // for a night nobody is to see (a new game's first, NewGameMorning). Holds for one frame.
        bool SunAtOnce = false;
        // A host's drive (GameReplayDrive, issue #1849): a trace replay or the
        // fixture runner caps simulated time at DriveLimit and may pace it itself.
        // DrivePace: 0 the world's own pacing, 1 as fast as possible, 2 speed
        // DriveLevel. The state at an instant never depends on it.
        u64 DriveLimit = AdvanceRequest::kUnlimited;
        u8 DrivePace = 0;
        u32 DriveLevel = 0;

        [[nodiscard]] bool operator==(const KestrelClockRate&) const = default;
    };

    // KESTREL's simulated time (issue #1842): one per world, on the simulation
    // entity, created at the first simulation step when the scene authors none.
    //
    // The authored fields are developer configuration (T-10, AUD-02: no player-
    // adjustable calendar compression). The calendar fields are rules: they are in
    // the state digest. The pacing fields only decide how fast real time turns into
    // simulated time and are not. The player changes speed and advances time only
    // through the Kestrel.SetSimulationSpeed and Kestrel.AdvanceTo commands.
    struct KestrelClockComponent
    {
        // ── Calendar (rules; digested) ──
        OLO_SERIALIZE(Clamp, Min = 1, Max = 9999)
        i32 StartYear = 1950;
        OLO_SERIALIZE(Clamp, Min = 1, Max = 12)
        u32 StartMonth = 1;
        OLO_SERIALIZE(Clamp, Min = 1, Max = 31)
        u32 StartDay = 1;
        // Seconds per simulation tick; must divide 86 400.
        OLO_SERIALIZE(Clamp, Min = 1, Max = 86400)
        u32 TickSeconds = 60;
        OLO_SERIALIZE(Clamp, Min = 1, Max = 12)
        u32 SkiSeasonOpenMonth = 12;
        OLO_SERIALIZE(Clamp, Min = 1, Max = 31)
        u32 SkiSeasonOpenDay = 15;
        OLO_SERIALIZE(Clamp, Min = 1, Max = 12)
        u32 SkiSeasonCloseMonth = 4;
        OLO_SERIALIZE(Clamp, Min = 1, Max = 31)
        u32 SkiSeasonCloseDay = 15;
        // Minute of the day the lifts open and close.
        OLO_SERIALIZE(Clamp, Min = 1, Max = 1439)
        u32 LiftsOpenMinute = 8 * 60 + 30;
        OLO_SERIALIZE(Clamp, Min = 1, Max = 1439)
        u32 LiftsCloseMinute = 16 * 60 + 30;

        // ── Pacing (developer configuration; not digested) ──
        // Simulated seconds per real second at speeds 1 to 5 (T-01 tunables; 10 and 60 are
        // the owner's, #2283). The one place that says so. A longer way is an advance's.
        OLO_SERIALIZE(Clamp, Min = 1, Max = 10000000)
        u32 Speed1Rate = 10;
        OLO_SERIALIZE(Clamp, Min = 1, Max = 10000000)
        u32 Speed2Rate = 30;
        OLO_SERIALIZE(Clamp, Min = 1, Max = 10000000)
        u32 Speed3Rate = 60;
        OLO_SERIALIZE(Clamp, Min = 1, Max = 10000000)
        u32 Speed4Rate = 600;
        OLO_SERIALIZE(Clamp, Min = 1, Max = 10000000)
        u32 Speed5Rate = 3600;
        // The speed a new world starts at (0 = paused).
        OLO_SERIALIZE(Clamp, Min = 0, Max = 5)
        u32 StartSpeed = 1;
        // Saturation guards per engine step: instants processed, and wall-clock
        // microseconds (0 = no wall-clock limit).
        OLO_SERIALIZE(Clamp, Min = 1, Max = 1000000)
        u32 MaxInstantsPerStep = 4096;
        OLO_SERIALIZE(Clamp, Min = 0, Max = 1000000)
        u32 StepBudgetMicroseconds = 8000;
        // The stop conditions the HUD offers for an advance (ClockEventBit mask).
        OLO_SERIALIZE(Clamp, Min = 0, Max = 2047)
        u32 DefaultStopMask = kDefaultStopMask;
        // Visit every tick instead of jumping to the next event: the step-by-step
        // reference, for tests and diagnosis.
        bool ElementaryTicks = false;
        // Whether the clock drives the scene's TimeOfDayComponent (the sun).
        bool DriveTimeOfDay = true;

        // ── Runtime ──
        // Authoritative: saved and digested.
        OLO_SERIALIZE(Skip)
        ClockState State;
        // Saved, not digested.
        OLO_SERIALIZE(Skip)
        KestrelClockPacing Pacing;
        // Neither.
        OLO_SERIALIZE(Skip)
        KestrelClockRate Rate;

        [[nodiscard]] bool operator==(const KestrelClockComponent&) const = default;
    };
} // namespace Kestrel
