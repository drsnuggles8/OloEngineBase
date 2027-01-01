#include "OloEnginePCH.h"

#include "Kestrel/Time/KestrelClockSystem.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelSimulationComponent.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelWeather.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/Archive.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <format>
#include <limits>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace Kestrel
{
    using namespace OloEngine;

    namespace
    {
        constexpr u64 kMicrosPerSecond = 1'000'000;
        // The least cap on how fast the shown sun moves, in game hours per real
        // second (PresentClockSystem). Its own number: slower speeds (#2283) must not
        // make the sun take longer to catch up after an advance.
        constexpr f32 kSolarHandoffHoursPerSecond = 6.0f;

        [[nodiscard]] u64 SaturatingAdd(u64 a, u64 b) noexcept
        {
            return a > std::numeric_limits<u64>::max() - b ? std::numeric_limits<u64>::max() : a + b;
        }

        [[nodiscard]] u64 SaturatingMul(u64 a, u64 b) noexcept
        {
            return b != 0 && a > std::numeric_limits<u64>::max() / b ? std::numeric_limits<u64>::max() : a * b;
        }

        // The real time of one engine step, in whole microseconds. A non-finite or
        // negative step is no time at all.
        [[nodiscard]] u64 RealMicroseconds(Timestep ts) noexcept
        {
            const f64 seconds = static_cast<f64>(static_cast<f32>(ts));
            if (!std::isfinite(seconds) || seconds <= 0.0)
                return 0;
            return static_cast<u64>(std::llround(std::min(seconds, 3600.0) * static_cast<f64>(kMicrosPerSecond)));
        }

        template<typename SceneT, typename ResultT>
        ResultT* FindIn(SceneT& scene)
        {
            ResultT* found = nullptr;
            u64 foundId = 0;
            auto view = scene.template GetAllEntitiesWith<IDComponent, KestrelClockComponent>();
            for (const auto entity : view)
            {
                const u64 id = static_cast<u64>(view.template get<IDComponent>(entity).ID);
                if (!found || id < foundId)
                {
                    found = &view.template get<KestrelClockComponent>(entity);
                    foundId = id;
                }
            }
            return found;
        }

        // A fresh rate window: after a change of speed the old window measured
        // another target.
        void ResetRateWindow(KestrelClockRate& rate)
        {
            rate.WindowRealMicroseconds = 0;
            rate.WindowSimulatedSeconds = 0;
            rate.WindowSaturated = false;
        }

        [[nodiscard]] f64 AchievedRate(const KestrelClockRate& rate) noexcept
        {
            if (rate.LastRealMicroseconds == 0)
                return 0.0;
            return static_cast<f64>(rate.LastSimulatedSeconds) * static_cast<f64>(kMicrosPerSecond) /
                   static_cast<f64>(rate.LastRealMicroseconds);
        }

        void FinishAdvance(KestrelClockComponent& clock, ClockStopReason reason, const ClockEvent* event)
        {
            KestrelClockPacing& pacing = clock.Pacing;
            pacing.Advancing = false;
            pacing.Speed = 0;
            pacing.OwedMicroseconds = 0;
            pacing.LastStop = {};
            pacing.LastStop.Reason = reason;
            pacing.LastStop.At = clock.State.Now;
            if (event)
            {
                pacing.LastStop.EventClass = event->Class;
                pacing.LastStop.Code = event->Kind;
                pacing.LastStop.EventDue = event->Due;
                pacing.LastStop.EventSequence = event->Sequence;
            }
            ResetRateWindow(clock.Rate);
        }

        // The speed the clock runs at: an advance's own speed while one runs.
        [[nodiscard]] u32 EffectiveSpeed(const KestrelClockPacing& pacing) noexcept
        {
            return pacing.Advancing ? pacing.AdvanceSpeed : pacing.Speed;
        }

        // Closes the rate window once a real second has been fed, and at least one
        // tick: at the watch speed a tick takes a minute (or at once with
        // `closeNow`: an advance that ends publishes its own rate, not one diluted by
        // the paused steps after it), and says so in the log when the clock saturates
        // or recovers.
        void RecordRate(KestrelClockComponent& clock, u64 realMicros, u64 simulatedSeconds, bool saturated, u64 targetRate, bool closeNow = false)
        {
            KestrelClockRate& rate = clock.Rate;
            rate.WindowRealMicroseconds += realMicros;
            rate.WindowSimulatedSeconds += simulatedSeconds;
            rate.WindowSaturated = rate.WindowSaturated || saturated;
            const u64 tick = targetRate ? static_cast<u64>(clock.TickSeconds) * kMicrosPerSecond / targetRate : 0;
            if (rate.WindowRealMicroseconds == 0 || (rate.WindowRealMicroseconds < std::max(kMicrosPerSecond, tick) && !closeNow))
                return;

            rate.LastRealMicroseconds = rate.WindowRealMicroseconds;
            rate.LastSimulatedSeconds = rate.WindowSimulatedSeconds;
            rate.LastTargetRate = targetRate;
            const bool wasSaturated = rate.Saturated;
            rate.Saturated = rate.WindowSaturated;
            ResetRateWindow(rate);

            if (rate.Saturated)
            {
                // On entering saturation, then once every ten seconds while it lasts.
                if (!wasSaturated || ++rate.SaturatedWindows % 10 == 0)
                {
                    OLO_WARN("[Kestrel] The simulation is saturated at speed {}: {:.0f} simulated seconds per real second achieved "
                             "of the {} asked. Simulated time runs slower; no event is skipped.",
                             EffectiveSpeed(clock.Pacing), AchievedRate(rate), targetRate);
                }
                if (!wasSaturated)
                    rate.SaturatedWindows = 0;
            }
            else if (wasSaturated)
            {
                rate.SaturatedWindows = 0;
                OLO_INFO("[Kestrel] The simulation keeps up again: {:.0f} simulated seconds per real second of the {} asked.",
                         AchievedRate(rate), targetRate);
            }
        }

        // Kestrel.Clock: turn this engine step's real time into simulated time.
        void ClockSystem(Scene& scene, Timestep ts)
        {
            KestrelClockComponent& clock = Clock::Ensure(scene);
            const CalendarConfig config = Clock::ConfigOf(clock);
            // A tick changed during Play leaves Now off the new grid: the clock
            // would no longer agree with its own step-by-step reference. Stopped,
            // loudly, like any calendar it cannot run on.
            const bool usable = IsCalendarConfigUsable(config);
            if (!usable || clock.State.Now % config.TickSeconds != 0)
            {
                if (!clock.Rate.ConfigErrorReported)
                {
                    clock.Rate.ConfigErrorReported = true;
                    OLO_ERROR("[Kestrel] The simulation clock is stopped: {}",
                              usable ? std::format("simulated second {} is off the {} s tick grid (the tick was changed during play); "
                                                   "restore TickSeconds or start the world again",
                                                   clock.State.Now, config.TickSeconds)
                                     : std::format("its calendar is not usable. {}", ValidateCalendarConfig(config)));
                }
                return;
            }
            clock.Rate.ConfigErrorReported = false;

            Clock::SceneListeners listeners(scene, config, Clock::ListenerRegistry());
            listeners.Prepare(clock.State);

            KestrelClockPacing& pacing = clock.Pacing;
            const u64 realMicros = RealMicroseconds(ts);
            const u64 tickMicros = static_cast<u64>(config.TickSeconds) * kMicrosPerSecond;
            // A host's drive (issue #1849). A driven clock ignores the world's speed:
            // the host's cap holds it wherever the world was paused. It still honours
            // an advance in progress and its stop conditions, and a failed month
            // close stays stuck until a speed command, as it did when recorded.
            const bool driven = clock.Rate.DrivePace != kDriveOwnPace;
            if (driven && !pacing.Advancing && pacing.LastStop.Reason == ClockStopReason::MonthCloseFailed)
                return;
            const bool asFastAsPossible = driven ? clock.Rate.DrivePace == kDriveFastPace || clock.Rate.DriveLevel == 0
                                                 : pacing.Advancing && pacing.AdvanceSpeed == 0;
            const u32 speed = driven ? clock.Rate.DriveLevel : pacing.Advancing ? pacing.AdvanceSpeed
                                                                                : pacing.Speed;
            const u64 rate = asFastAsPossible ? 0 : Clock::RateOf(clock, speed);

            AdvanceRequest request;
            request.MaxInstants = clock.MaxInstantsPerStep;
            // The instant limit above still bounds a step; the wall-clock one would
            // make a filmed step's progress depend on how busy the machine is.
            request.WallBudgetMicroseconds = GameModuleHost::IsHostTimeFixed() ? 0 : clock.StepBudgetMicroseconds;
            request.ElementaryTicks = clock.ElementaryTicks;
            if (!asFastAsPossible)
            {
                if (rate == 0)
                {
                    // Paused: no time passes, but what is due now (the world's first
                    // instant, an alert a command raised) is delivered now, as an
                    // advance would deliver it before moving.
                    AdvanceRequest drainOnly = request;
                    drainOnly.MaxTicks = 0;
                    if (pacing.LastStop.Reason != ClockStopReason::MonthCloseFailed)
                    {
                        if (const auto drained = Clock::Advance(clock.State, config, drainOnly, &listeners);
                            drained.Stop == AdvanceStop::MonthCloseFailed)
                            FinishAdvance(clock, ClockStopReason::MonthCloseFailed, nullptr);
                    }
                    // Paused is not a rate: the last running window stays published,
                    // and nothing is saturated (nor "keeps up again") while nothing runs.
                    ResetRateWindow(clock.Rate);
                    clock.Rate.Saturated = false;
                    clock.Rate.SaturatedWindows = 0;
                    return;
                }
                pacing.OwedMicroseconds = SaturatingAdd(pacing.OwedMicroseconds, SaturatingMul(realMicros, rate));
                request.MaxTicks = pacing.OwedMicroseconds / tickMicros;
            }
            if (pacing.Advancing)
            {
                request.Target = pacing.AdvanceTarget;
                request.StopMask = pacing.AdvanceStopMask;
            }
            // A player's speed stops once at the end of the ski season, at the same instant whatever the speed (#2179).
            const bool playing = !driven && !pacing.Advancing;
            if (playing)
                request.StopMask = pacing.AdvanceStopMask & Clock::kSpeedStops;
            // A host's cap is a hard limit. Advance rounds a target up to the tick
            // grid, so a cap off the grid is floored onto it: the clock stops at the
            // last instant before the cap and never passes it. (A fixture command at
            // such an instant is reached late or not at all, and the runner says so.)
            const u64 rawLimit = clock.Rate.DriveLimit;
            const u64 driveLimit = rawLimit == AdvanceRequest::kUnlimited ? rawLimit : rawLimit - rawLimit % config.TickSeconds;
            request.Target = std::min(request.Target, driveLimit);

            const AdvanceResult result = Clock::Advance(clock.State, config, request, &listeners);
            const bool budgetStopped = result.Stop == AdvanceStop::InstantLimit || result.Stop == AdvanceStop::WallBudget;
            if (!asFastAsPossible)
            {
                pacing.OwedMicroseconds -= std::min(pacing.OwedMicroseconds, SaturatingMul(result.Ticks, tickMicros));
                // Real time the budgets could not turn into simulated time is let go:
                // the next steps are not rushed to catch up, and nothing is skipped.
                if (budgetStopped)
                    pacing.OwedMicroseconds %= tickMicros;
            }
            const u64 simulated = SaturatingMul(result.Ticks, config.TickSeconds);

            if (result.Stop == AdvanceStop::MonthCloseFailed)
            {
                RecordRate(clock, realMicros, simulated, false, rate, /*closeNow=*/true);
                FinishAdvance(clock, ClockStopReason::MonthCloseFailed, nullptr);
                return;
            }
            // Stopped by the host's cap, not by the advance: nothing ends here.
            if (result.Stop == AdvanceStop::Target &&
                driveLimit != AdvanceRequest::kUnlimited &&
                (!pacing.Advancing || pacing.AdvanceTarget == AdvanceRequest::kUnlimited ||
                 clock.State.Now < Calendar::CeilToTick(pacing.AdvanceTarget, config)))
            {
                RecordRate(clock, realMicros, simulated, false, rate);
                return;
            }
            if (result.Stop == AdvanceStop::Target || result.Stop == AdvanceStop::Event)
            {
                const bool byEvent = result.Stop == AdvanceStop::Event;
                RecordRate(clock, realMicros, simulated, false, rate, /*closeNow=*/true);
                FinishAdvance(clock, byEvent ? ClockStopReason::Event : ClockStopReason::Target, byEvent ? &result.StopEvent : nullptr);
                const CalendarDate date = Calendar::DateOf(clock.State.Now, config);
                OLO_INFO("[Kestrel] The {} stopped at {:04}-{:02}-{:02} {:02}:{:02} (simulated second {}): {}", playing ? "clock" : "advance", date.Year, date.Month,
                         date.Day, date.SecondOfDay / 3600, date.SecondOfDay / 60 % 60, clock.State.Now,
                         byEvent ? std::format("a {} event (code {})", ClockEventClassName(result.StopEvent.Class), result.StopEvent.Kind)
                                 : std::string("it reached its target"));
                return;
            }
            // An advance as fast as possible always spends its budget; that is its
            // speed, not saturation.
            RecordRate(clock, realMicros, simulated, budgetStopped && !asFastAsPossible, rate);
        }

        // Gives the sun the clock paused back to the engine's own clock, unless it is
        // `keep` (the sun the clock goes on driving).
        void ReleasePausedSun(Scene& scene, KestrelClockComponent& clock, u64 keep)
        {
            if (clock.Rate.PausedTimeOfDayEntity == 0 || clock.Rate.PausedTimeOfDayEntity == keep)
                return;
            if (auto previous = scene.TryGetEntityWithUUID(UUID(clock.Rate.PausedTimeOfDayEntity)); previous && previous->HasComponent<TimeOfDayComponent>())
                previous->GetComponent<TimeOfDayComponent>().m_Paused = false;
            clock.Rate.PausedTimeOfDayEntity = 0;
            clock.Rate.SolarHandoff = false;
        }

        Entity FindDrivenSun(Scene& scene)
        {
            // Match the engine's first enabled sun in single-component view order.
            auto view = scene.GetAllEntitiesWith<TimeOfDayComponent>();
            for (const auto entity : view)
            {
                if (view.get<TimeOfDayComponent>(entity).m_Enabled)
                    return { entity, &scene };
            }
            return {};
        }

        f32 CalendarSolarHour(const CalendarConfig& config, const CalendarDate& date, const KestrelClockPacing& pacing)
        {
            // Include the part of a tick still owed so ordinary playback moves
            // smoothly between clock ticks.
            const bool running = pacing.Advancing || pacing.Speed > 0;
            const u64 tickMicros = static_cast<u64>(config.TickSeconds) * kMicrosPerSecond;
            const f64 owedSeconds = running ? static_cast<f64>(std::min(pacing.OwedMicroseconds, tickMicros)) /
                                                  static_cast<f64>(kMicrosPerSecond)
                                            : 0.0;
            const f64 secondOfDay = std::fmod(static_cast<f64>(date.SecondOfDay) + owedSeconds, static_cast<f64>(kSecondsPerDay));
            return static_cast<f32>(secondOfDay / 3600.0);
        }

        void SetSolarFrame(TimeOfDayComponent& sun, const KestrelGeoReferenceComponent& reference)
        {
            sun.m_LatitudeDegrees = reference.LatitudeDegrees;
            sun.m_NorthOffsetDegrees = reference.NorthOffsetDegrees;
            sun.m_MirrorAzimuth = reference.MirrorAzimuth;
        }

        // After a scene file loads (Edit and Play): m_MirrorAzimuth is not
        // serialized, so without this an Edit-mode sun scrubbed to 09:00 sits on
        // the opposite east/west side from Play. Only the sun the clock drives,
        // and only when the scene has a geo-reference; other scenes keep the
        // engine default.
        void LoadClockPresentation(Scene& scene)
        {
            const auto* geo = GeoReference::FindReference(scene);
            if (!geo)
                return;
            if (Entity sun = FindDrivenSun(scene); sun)
                SetSolarFrame(sun.GetComponent<TimeOfDayComponent>(), *geo);
        }

        void RestoreClockPresentation(Scene& scene)
        {
            Weather::RestorePresentation(scene);
            auto* clock = Clock::Find(scene);
            if (!clock || !clock->DriveTimeOfDay)
                return;
            const CalendarConfig config = Clock::ConfigOf(*clock);
            if (!IsCalendarConfigUsable(config) || clock->State.Now % config.TickSeconds != 0)
                return;
            if (Entity sun = FindDrivenSun(scene); sun)
            {
                auto& timeOfDay = sun.GetComponent<TimeOfDayComponent>();
                // Keep the checkpoint's visible hour, including a daylight
                // handoff, and restore the map frame before the first render.
                if (const auto* geo = GeoReference::FindReference(scene))
                    SetSolarFrame(timeOfDay, *geo);
                if (timeOfDay.m_Paused)
                {
                    clock->Rate.PausedTimeOfDayEntity = static_cast<u64>(sun.GetComponent<IDComponent>().ID);
                    const CalendarDate date = Calendar::DateOf(clock->State.Now, config);
                    clock->Rate.SolarHandoff = !Math::BitwiseEqual(timeOfDay.m_TimeOfDayHours, CalendarSolarHour(config, date, clock->Pacing));
                }
            }
        }

        // Kestrel.ClockPresentation: publish the clock for the HUD, and drive the sun.
        // Reads the clock; nothing it writes is read back by the simulation.
        void PresentClockSystem(Scene& scene, Timestep ts)
        {
            KestrelClockComponent* clock = Clock::Find(scene);
            // In a pause clouds, their shadows, snowfall and trees stand still (owner, 25 December 2026, #2281).
            scene.SetWeatherPaused(clock && clock->Pacing.Speed == 0 && !clock->Pacing.Advancing && clock->Rate.DrivePace == kDriveOwnPace);
            if (!clock)
                return;
            const CalendarConfig config = Clock::ConfigOf(*clock);
            if (!IsCalendarConfigUsable(config) || clock->State.Now % config.TickSeconds != 0)
            {
                // A stopped clock drives nothing: the sun goes back to the engine
                // rather than hanging at the last driven time. ClockSystem said why.
                ReleasePausedSun(scene, *clock, 0);
                (void)scene.GetGameState().Views.BeginPublish(Clock::kView, 0);
                return;
            }
            const u64 monthEnd = Clock::PendingMonthEnd(clock->State, config);
            const u64 presentedInstant = monthEnd == Clock::kNever ? clock->State.Now : monthEnd - config.TickSeconds;
            const CalendarDate date = Calendar::DateOf(presentedInstant, config);
            const KestrelClockPacing& pacing = clock->Pacing;

            auto writer = scene.GetGameState().Views.BeginPublish(Clock::kView, 1);
            const auto put = [&writer]<typename T>(std::string_view column, T value)
            {
                if (const auto values = writer.template Column<T>(column); values.size() == 1)
                    values[0] = value;
            };
            put(Clock::kViewNow, clock->State.Now);
            put(Clock::kViewYear, date.Year);
            put(Clock::kViewMonth, date.Month);
            put(Clock::kViewDay, date.Day);
            put(Clock::kViewDayOfYear, date.DayOfYear);
            put(Clock::kViewSecondOfDay, date.SecondOfDay);
            put(Clock::kViewSeason, static_cast<u32>(Calendar::SeasonOf(date.Month)));
            put(Clock::kViewPhase, static_cast<u32>(Calendar::PhaseAt(presentedInstant, config)));
            put(Clock::kViewSpeed, pacing.Speed);
            put(Clock::kViewLastRunningSpeed, pacing.LastRunningSpeed);
            put(Clock::kViewMaxSpeed, Clock::kMaxSpeed);
            put(Clock::kViewAdvancing, pacing.Advancing ? 1u : 0u);
            put(Clock::kViewAdvanceSpeed, pacing.AdvanceSpeed);
            put(Clock::kViewAdvanceTarget, pacing.AdvanceTarget);
            put(Clock::kViewAdvanceStopMask, pacing.AdvanceStopMask);
            put(Clock::kViewDefaultStopMask, clock->DefaultStopMask);
            put(Clock::kViewStopReason, static_cast<u32>(pacing.LastStop.Reason));
            put(Clock::kViewStopClass, static_cast<u32>(pacing.LastStop.EventClass));
            put(Clock::kViewStopCode, pacing.LastStop.Code);
            put(Clock::kViewStopAt, pacing.LastStop.At);
            put(Clock::kViewStopDue, pacing.LastStop.EventDue);
            put(Clock::kViewTargetRate, static_cast<f32>(clock->Rate.LastTargetRate));
            put(Clock::kViewAchievedRate, static_cast<f32>(AchievedRate(clock->Rate)));
            put(Clock::kViewSaturated, clock->Rate.Saturated ? 1u : 0u);
            put(Clock::kViewTickSeconds, config.TickSeconds);
            put(Clock::kViewStartYear, config.StartYear);
            put(Clock::kViewStartMonth, config.StartMonth);
            put(Clock::kViewStartDay, config.StartDay);
            put(Clock::kViewLiftsOpenSecond, config.LiftsOpenSecond);
            put(Clock::kViewSeasonOpenMonth, config.SkiSeasonOpenMonth);
            put(Clock::kViewSeasonOpenDay, config.SkiSeasonOpenDay);
            put(Clock::kViewSeasonCloseMonth, config.SkiSeasonCloseMonth);
            put(Clock::kViewSeasonCloseDay, config.SkiSeasonCloseDay);

            Entity driven = clock->DriveTimeOfDay ? FindDrivenSun(scene) : Entity{};
            const u64 drivenId = driven ? static_cast<u64>(driven.GetComponent<IDComponent>().ID) : 0;
            // A sun the clock paused and no longer drives (the drive turned off, or
            // another sun now comes first) goes back to the engine's own clock.
            ReleasePausedSun(scene, *clock, drivenId);
            if (!driven)
                return;
            {
                auto& timeOfDay = driven.GetComponent<TimeOfDayComponent>();
                const auto* geo = GeoReference::FindReference(scene);
                // The shown sun follows the calendar's hour forward, never
                // faster than a cap: at least six game hours per real second,
                // speed 5's tempo and twice the clock's own rate. Every
                // numbered speed moves slower than that, so there the sun is
                // the calendar's own hour, night included (D-13). An advance
                // as fast as possible jumps days per frame, or ends inside one
                // step: the sun then runs at the cap instead of strobing or
                // cutting, and catches up with the calendar's hour afterwards.
                const bool hostDriven = clock->Rate.DrivePace != kDriveOwnPace;
                const bool asFastAsPossible = hostDriven ? clock->Rate.DrivePace == kDriveFastPace || clock->Rate.DriveLevel == 0
                                                         : pacing.Advancing && pacing.AdvanceSpeed == 0;
                const u32 speed = hostDriven ? clock->Rate.DriveLevel : EffectiveSpeed(pacing);
                const f32 realSeconds = static_cast<f32>(RealMicroseconds(ts)) / static_cast<f32>(kMicrosPerSecond);
                const f32 tempoHoursPerSecond = static_cast<f32>(Clock::RateOf(*clock, Clock::kMaxSpeed)) / 3600.0f;
                const f32 calendarHoursPerSecond = asFastAsPossible || speed == 0 ? 0.0f : static_cast<f32>(Clock::RateOf(*clock, speed)) / 3600.0f;
                const f32 shownHour = timeOfDay.m_TimeOfDayHours;
                const bool continuing = !std::exchange(clock->Rate.SunAtOnce, false) && clock->Rate.PausedTimeOfDayEntity == drivenId && std::isfinite(shownHour);
                f32 nextHour = CalendarSolarHour(config, date, pacing);
                // The day that goes with the shown hour, so the engine sees one
                // continuous time: the calendar's, one later when the owed part
                // of a tick has already carried the hour past midnight.
                const auto nextDay = [](u32 day)
                { return day >= 365u ? 1u : day + 1u; };
                u32 shownDay = std::min(date.DayOfYear, 365u);
                if (nextHour + 1e-4f < static_cast<f32>(date.SecondOfDay) / 3600.0f)
                    shownDay = nextDay(shownDay);
                clock->Rate.SolarHandoff = false;
                if (continuing)
                {
                    const f32 step = std::max({ kSolarHandoffHoursPerSecond, tempoHoursPerSecond, 2.0f * calendarHoursPerSecond }) * realSeconds;
                    const f32 ahead = std::fmod(nextHour - shownHour + 48.0f, 24.0f);
                    // Up to a tick behind the shown hour is caught up, not a day
                    // ahead: pausing drops the owed part of a tick from the
                    // calendar's hour, which steps it back by up to one tick.
                    const f32 tickHours = static_cast<f32>(config.TickSeconds) / 3600.0f;
                    if (ahead > step && 24.0f - ahead > tickHours + 1e-3f)
                    {
                        nextHour = std::fmod(shownHour + step, 24.0f);
                        clock->Rate.SolarHandoff = true;
                        // Catching up, the shown day turns only at the shown
                        // midnight; it meets the calendar's when the sun does.
                        const u32 previousDay = static_cast<u32>(std::clamp(timeOfDay.m_DayOfYear, 1, 365));
                        shownDay = nextHour < shownHour ? nextDay(previousDay) : previousDay;
                    }
                }
                timeOfDay.m_TimeOfDayHours = nextHour;
                timeOfDay.m_DayOfYear = static_cast<i32>(shownDay);
                if (geo)
                    SetSolarFrame(timeOfDay, *geo);
                // The engine's own clock would otherwise move the sun on its own.
                // Remembered, so turning DriveTimeOfDay off hands the sun back.
                timeOfDay.m_Paused = true;
                clock->Rate.PausedTimeOfDayEntity = drivenId;
            }
        }

        GameCommandVerdict ValidateSetSpeed(const Scene&, const SetSimulationSpeedCommand& command)
        {
            if (!Clock::IsPlayerSpeed(command.Speed))
                return GameCommandVerdict::Refuse(std::format("the speed is 0 (paused) to {}, or {} to watch, and {} is not", Clock::kMaxSpeed,
                                                              Clock::kWatchSpeed, command.Speed));
            if ((command.StopMask & ~Clock::kSpeedStops) != 0)
                return GameCommandVerdict::Refuse(std::format("a speed stops at the end of the ski season ({:#x}) or not at all, and {:#x} asks for more",
                                                              Clock::kSpeedStops, command.StopMask));
            if (command.Borrowed > 1)
                return GameCommandVerdict::Refuse(std::format("a speed is borrowed (1) or not (0), and {} is neither", command.Borrowed));
            return GameCommandVerdict::Accept();
        }

        void ApplySetSpeed(Scene& scene, const SetSimulationSpeedCommand& command)
        {
            KestrelClockComponent& clock = Clock::Ensure(scene);
            if (clock.Pacing.Advancing)
                FinishAdvance(clock, ClockStopReason::Cancelled, nullptr);
            else if (command.Speed != 0 || clock.Pacing.LastStop.Reason != ClockStopReason::MonthCloseFailed)
                clock.Pacing.LastStop = {};
            clock.Pacing.Speed = command.Speed;
            clock.Pacing.AdvanceStopMask = command.StopMask;
            if (command.Speed != 0 && command.Borrowed == 0)
                clock.Pacing.LastRunningSpeed = command.Speed;
            ResetRateWindow(clock.Rate);
        }

        GameCommandVerdict ValidateAdvanceTo(const Scene& scene, const AdvanceToCommand& command)
        {
            if (command.Target == 0 && command.StopMask == 0)
                return GameCommandVerdict::Refuse("an advance needs a target date, a stop condition or both; it has neither and would never stop");
            if ((command.StopMask & ~kAllClockEventsMask) != 0)
            {
                return GameCommandVerdict::Refuse(
                    std::format("stop mask {:#x} names an event class that does not exist; the classes are {:#x}", command.StopMask, kAllClockEventsMask));
            }
            if (command.Speed > Clock::kMaxSpeed)
            {
                return GameCommandVerdict::Refuse(
                    std::format("an advance runs at speed 1 to {}, or 0 for as fast as possible, and {} is not", Clock::kMaxSpeed, command.Speed));
            }
            // Every tick divides a day, so a target within a day of the end of u64
            // could round up past it: such a target, and the reserved "no target"
            // value, can never be reached.
            if (command.Target > AdvanceRequest::kUnlimited - kSecondsPerDay)
            {
                return GameCommandVerdict::Refuse(std::format("the target, simulated second {}, is past the last instant the clock can reach",
                                                              command.Target));
            }
            if (const u64 now = Clock::Now(scene); command.Target != 0 && command.Target <= now)
            {
                return GameCommandVerdict::Refuse(
                    std::format("the target, simulated second {}, is not in the future: the clock is at {}", command.Target, now));
            }
            return GameCommandVerdict::Accept();
        }

        void ApplyAdvanceTo(Scene& scene, const AdvanceToCommand& command)
        {
            KestrelClockComponent& clock = Clock::Ensure(scene);
            KestrelClockPacing& pacing = clock.Pacing;
            pacing.Advancing = true;
            pacing.AdvanceTarget = command.Target != 0 ? command.Target : AdvanceRequest::kUnlimited;
            pacing.AdvanceStopMask = command.StopMask;
            pacing.AdvanceSpeed = command.Speed;
            if (command.Speed != 0)
                pacing.LastRunningSpeed = command.Speed;
            pacing.LastStop = {};
            ResetRateWindow(clock.Rate);
        }

        // ── Save-game block ─────────────────────────────────────────────────
        // Version 1:
        //   u32 version;
        //   authored fields, in declaration order: i32 StartYear, u32 StartMonth,
        //     StartDay, TickSeconds, SkiSeasonOpenMonth, SkiSeasonOpenDay,
        //     SkiSeasonCloseMonth, SkiSeasonCloseDay, LiftsOpenMinute,
        //     LiftsCloseMinute, Speed1Rate..Speed5Rate, StartSpeed,
        //     MaxInstantsPerStep, StepBudgetMicroseconds, DefaultStopMask,
        //     u8 ElementaryTicks, u8 DriveTimeOfDay;
        //   state: u64 Now, CalendarCursor, u8 StartDelivered, u64 DeliveredAtNow,
        //     NextSequence, Accrued LiftsOpen, Night,
        //     OffSeason; u32 class count, u64 per class Delivered; u32 event count,
        //     then per event (heap order) u64 Due, Sequence, Payload, u32 Kind,
        //     u8 Class, u8 Reserved0, u16 Reserved1;
        //   pacing: u8 Initialized, u32 Speed, u64 OwedMicroseconds, u8 Advancing,
        //     u32 AdvanceSpeed, u64 AdvanceTarget, u32 AdvanceStopMask, then the last
        //     stop: u8 Reason, u8 EventClass, u16 Reserved, u32 Code, u64 At,
        //     EventDue, EventSequence.
        // The rate window is diagnostic and not saved.
        // Version 2 appends the last running speed.
        // Version 3 adds the MonthEnd delivery counter and month-close failure stop reason.
        constexpr u32 kSaveGameVersion = 3;

        void SerializeBool(FArchive& ar, bool& value)
        {
            u8 byte = value ? 1 : 0;
            ar << byte;
            value = byte != 0;
        }

        [[nodiscard]] bool Malformed(FArchive& ar, std::string_view why)
        {
            OLO_ERROR("[Kestrel] The save's clock block is malformed: {}", why);
            ar.SetError();
            return false;
        }

        void SerializeClockSaveGame(FArchive& ar, KestrelClockComponent& clock)
        {
            u32 version = kSaveGameVersion;
            ar << version;
            if (ar.IsLoading() && version != kSaveGameVersion)
            {
                OLO_ERROR("[Kestrel] The save's clock block is version {}; this build reads version {}. The save is from another "
                          "build: load it with that build, or start a new game in this one.",
                          version, kSaveGameVersion);
                ar.SetError();
                return;
            }

            ar << clock.StartYear << clock.StartMonth << clock.StartDay << clock.TickSeconds << clock.SkiSeasonOpenMonth << clock.SkiSeasonOpenDay
               << clock.SkiSeasonCloseMonth << clock.SkiSeasonCloseDay << clock.LiftsOpenMinute << clock.LiftsCloseMinute;
            ar << clock.Speed1Rate << clock.Speed2Rate << clock.Speed3Rate << clock.Speed4Rate << clock.Speed5Rate << clock.StartSpeed
               << clock.MaxInstantsPerStep << clock.StepBudgetMicroseconds << clock.DefaultStopMask;
            SerializeBool(ar, clock.ElementaryTicks);
            SerializeBool(ar, clock.DriveTimeOfDay);

            ClockState& state = clock.State;
            ar << state.Now << state.CalendarCursor;
            SerializeBool(ar, state.StartDelivered);
            ar << state.DeliveredAtNow << state.NextSequence << state.Accrued.LiftsOpen << state.Accrued.Night << state.Accrued.OffSeason;
            u32 classCount = static_cast<u32>(kClockEventClassCount);
            ar << classCount;
            if (ar.IsLoading() && classCount != kClockEventClassCount)
            {
                (void)Malformed(ar, std::format("it counts {} event classes; this build has {}", classCount, kClockEventClassCount));
                return;
            }
            for (u64& delivered : state.Delivered)
                ar << delivered;

            std::vector<ClockEvent> events = ar.IsLoading() ? std::vector<ClockEvent>{} : state.Queue.Events();
            u32 eventCount = static_cast<u32>(events.size());
            ar << eventCount;
            if (ar.IsLoading())
            {
                if (ar.IsError() || eventCount > Clock::kMaxSavedEvents)
                {
                    (void)Malformed(ar, std::format("it holds {} queued events; at most {} are accepted", eventCount, Clock::kMaxSavedEvents));
                    return;
                }
                // A count longer than what is left is a truncated block: refused
                // before the allocation, not after it.
                constexpr i64 kSerializedEventBytes = 8 + 8 + 8 + 4 + 1 + 1 + 2;
                const i64 position = ar.Tell();
                const i64 size = ar.TotalSize();
                if (position != INDEX_NONE && size != INDEX_NONE && static_cast<i64>(eventCount) * kSerializedEventBytes > size - position)
                {
                    (void)Malformed(ar, std::format("it counts {} queued events but holds only {} bytes for them", eventCount, size - position));
                    return;
                }
                events.resize(eventCount);
            }
            for (ClockEvent& event : events)
            {
                u8 eventClass = static_cast<u8>(event.Class);
                ar << event.Due << event.Sequence << event.Payload << event.Kind << eventClass << event.Reserved0 << event.Reserved1;
                event.Class = static_cast<ClockEventClass>(eventClass);
                if (ar.IsLoading() && (event.Class != ClockEventClass::Scheduled && event.Class != ClockEventClass::Alert))
                {
                    (void)Malformed(ar, std::format("a queued event has class {}; only Scheduled and Alert events are queued", eventClass));
                    return;
                }
            }

            KestrelClockPacing& pacing = clock.Pacing;
            SerializeBool(ar, pacing.Initialized);
            ar << pacing.Speed << pacing.OwedMicroseconds;
            SerializeBool(ar, pacing.Advancing);
            ar << pacing.AdvanceSpeed << pacing.AdvanceTarget << pacing.AdvanceStopMask;
            u8 reason = static_cast<u8>(pacing.LastStop.Reason);
            u8 stopClass = static_cast<u8>(pacing.LastStop.EventClass);
            ar << reason << stopClass << pacing.LastStop.Reserved << pacing.LastStop.Code << pacing.LastStop.At << pacing.LastStop.EventDue
               << pacing.LastStop.EventSequence;
            ar << pacing.LastRunningSpeed;
            if (!ar.IsLoading() || ar.IsError())
                return;

            // Loading: refuse anything this build could not simulate from, rather
            // than load wrong state.
            pacing.LastStop.Reason = static_cast<ClockStopReason>(reason);
            pacing.LastStop.EventClass = static_cast<ClockEventClass>(stopClass);
            std::string errors;
            const CalendarConfig config = Clock::ConfigOf(clock, errors);
            if (!errors.empty())
            {
                (void)Malformed(ar, errors);
                return;
            }
            if (state.Now % config.TickSeconds != 0)
            {
                (void)Malformed(ar, std::format("simulated second {} is not on its {} s tick grid", state.Now, config.TickSeconds));
                return;
            }
            if (state.Now > Clock::LastInstant(config))
            {
                (void)Malformed(ar, std::format("simulated second {} is past the last instant the clock can hold", state.Now));
                return;
            }
            if (state.CalendarCursor > state.Now)
            {
                (void)Malformed(ar, "its calendar is delivered past its clock");
                return;
            }
            if (!state.StartDelivered && (state.Now != 0 || state.CalendarCursor != 0))
            {
                (void)Malformed(ar, "its clock has run without delivering the world's first instant");
                return;
            }
            if (state.DeliveredAtNow >= Clock::kMaxEventsPerInstant)
            {
                (void)Malformed(ar, "it counts more deliveries at its current second than any instant takes");
                return;
            }
            for (const ClockEvent& event : events)
            {
                if (event.Sequence == 0 || event.Sequence >= state.NextSequence)
                {
                    (void)Malformed(ar, std::format("a queued event has sequence {}, not below the next sequence {}", event.Sequence, state.NextSequence));
                    return;
                }
            }
            if (!state.Queue.Assign(std::move(events)))
            {
                (void)Malformed(ar, "its event queue is not in heap order");
                return;
            }
            for (u32 speed = 1; speed <= Clock::kMaxSpeed; ++speed)
            {
                if (Clock::RateOf(clock, speed) == 0)
                {
                    (void)Malformed(ar, std::format("speed {} has a rate of 0", speed));
                    return;
                }
            }
            if (clock.MaxInstantsPerStep == 0 || clock.StartSpeed > Clock::kMaxSpeed || (clock.DefaultStopMask & ~kAllClockEventsMask) != 0)
            {
                (void)Malformed(ar, "its step budget, start speed or default stop mask is out of range");
                return;
            }
            if (pacing.Advancing && pacing.AdvanceTarget == AdvanceRequest::kUnlimited && pacing.AdvanceStopMask == 0)
            {
                (void)Malformed(ar, "it holds an advance with neither a target nor a stop condition, which would never stop");
                return;
            }
            if (!Clock::IsPlayerSpeed(pacing.Speed) || !Clock::IsPlayerSpeed(pacing.LastRunningSpeed) ||
                pacing.AdvanceSpeed > Clock::kMaxSpeed || (pacing.AdvanceStopMask & ~kAllClockEventsMask) != 0 ||
                reason > static_cast<u8>(ClockStopReason::MonthCloseFailed) || stopClass > static_cast<u8>(ClockEventClass::Count))
            {
                (void)Malformed(ar, "its speed, advance or last stop is out of range");
                return;
            }
            clock.Rate = {};
        }
    } // namespace

    namespace Clock
    {
        std::span<const SceneListener> ListenerRegistry()
        {
            // Lifts after the ledger, whose month close they post into after; economy
            // before guests so midnight harvests yesterday's satisfied visitors before
            // Guests resets them and morning demand admissions run in the same tick;
            // guests after lifts, whose tick they run through, second by second, and end (#2191);
            // the patrol and the ski school after guests, so a crash is answered and a lesson
            // posted in the tick they happen in. At midnight the guests close the reputation's
            // day (#1860), so the patrol resets the response times after it has read them.
            static const std::array listeners{ Ledger::ClockListener(), Construction::ClockListener(), Weather::ClockListener(), Lifts::ClockListener(),
                                               Economy::ClockListener(), Guests::ClockListener(), Patrol::ClockListener(),
                                               SkiSchool::ClockListener(), Snow::ClockListener() };
            return listeners;
        }

        SceneListeners::SceneListeners(Scene& scene, const CalendarConfig& config, std::span<const SceneListener> listeners)
            : m_Scene(scene), m_Config(config), m_Listeners(listeners)
        {
        }

        void SceneListeners::Prepare(const ClockState& state) const
        {
            for (const SceneListener& listener : m_Listeners)
            {
                if (listener.Prepare)
                    listener.Prepare(m_Scene, m_Config, state);
            }
        }

        bool SceneListeners::TryCloseMonth(u64 boundaryTime)
        {
            // Closing the ledger is the single transaction that gates the
            // boundary. Other listeners observe the successful MonthEnd event.
            const auto closer = std::ranges::find_if(m_Listeners, [](const SceneListener& listener)
                                                     { return listener.CloseMonth != nullptr; });
            return closer == m_Listeners.end() || closer->CloseMonth(m_Scene, m_Config, boundaryTime);
        }

        u64 SceneListeners::NextElementaryTick(const ClockState& state, u64 from) const
        {
            u64 next = kNever;
            for (const SceneListener& listener : m_Listeners)
            {
                if (listener.NextTick)
                    next = std::min(next, listener.NextTick(m_Scene, m_Config, state, from));
            }
            return next;
        }

        struct TickObserverEntry
        {
            u64 Handle = 0;
            const Scene* Target = nullptr;
            Clock::TickObserver Callback;
        };

        std::atomic<u32> s_TickObserverCount{ 0 };
        std::mutex s_TickObserverMutex;
        std::vector<TickObserverEntry> s_TickObservers;
        u64 s_NextTickObserverHandle = 1;

        void NotifyTickObservers(const Scene& scene, const CalendarConfig& config, u64 start, u32 seconds)
        {
            std::vector<Clock::TickObserver> callbacks;
            {
                std::lock_guard lock(s_TickObserverMutex);
                for (const auto& entry : s_TickObservers)
                {
                    if (entry.Target == &scene && entry.Callback)
                        callbacks.push_back(entry.Callback);
                }
            }
            for (const auto& callback : callbacks)
                callback(scene, config, start, seconds);
        }

        void SceneListeners::OnTick(ClockState& state, u64 start, u32 seconds)
        {
            for (const SceneListener& listener : m_Listeners)
            {
                if (listener.NextTick && listener.Tick && listener.NextTick(m_Scene, m_Config, state, start) <= start)
                    listener.Tick(m_Scene, m_Config, state, start, seconds);
            }
            if (s_TickObserverCount.load(std::memory_order_relaxed) != 0)
                NotifyTickObservers(m_Scene, m_Config, start, seconds);
        }

        u64 AddTickObserver(const Scene& scene, TickObserver observer)
        {
            if (!observer)
                return 0;
            std::lock_guard lock(s_TickObserverMutex);
            const u64 handle = s_NextTickObserverHandle++;
            s_TickObservers.push_back({ handle, &scene, std::move(observer) });
            s_TickObserverCount.store(static_cast<u32>(s_TickObservers.size()), std::memory_order_relaxed);
            return handle;
        }

        void RemoveTickObserver(u64 handle)
        {
            if (handle == 0)
                return;
            std::lock_guard lock(s_TickObserverMutex);
            std::erase_if(s_TickObservers, [handle](const TickObserverEntry& entry)
                          { return entry.Handle == handle; });
            s_TickObserverCount.store(static_cast<u32>(s_TickObservers.size()), std::memory_order_relaxed);
        }

        void SceneListeners::OnEvent(ClockState& state, const ClockEvent& event)
        {
            for (const SceneListener& listener : m_Listeners)
            {
                if (listener.Event)
                    listener.Event(m_Scene, m_Config, state, event);
            }
        }

        KestrelClockComponent* Find(Scene& scene)
        {
            return FindIn<Scene, KestrelClockComponent>(scene);
        }

        const KestrelClockComponent* Find(const Scene& scene)
        {
            return FindIn<const Scene, const KestrelClockComponent>(scene);
        }

        KestrelClockComponent& Ensure(Scene& scene)
        {
            KestrelClockComponent* clock = Find(scene);
            if (!clock)
            {
                // Beside the simulation component that is simulated: the one on the
                // entity with the lowest id (Simulation::Find), authored or created.
                clock = &Simulation::WorldEntity(scene).AddComponent<KestrelClockComponent>();
            }
            if (!clock->Pacing.Initialized)
            {
                clock->Pacing.Initialized = true;
                clock->Pacing.Speed = std::min(clock->StartSpeed, kMaxSpeed);
                clock->Pacing.LastRunningSpeed = clock->Pacing.Speed;
            }
            return *clock;
        }

        CalendarConfig ConfigOf(const KestrelClockComponent& clock, std::string& errors)
        {
            const CalendarConfig config = ConfigOf(clock);
            errors = ValidateCalendarConfig(config);
            return config;
        }

        CalendarConfig ConfigOf(const KestrelClockComponent& clock)
        {
            CalendarConfig config;
            config.StartYear = clock.StartYear;
            config.StartMonth = clock.StartMonth;
            config.StartDay = clock.StartDay;
            config.TickSeconds = clock.TickSeconds;
            config.SkiSeasonOpenMonth = clock.SkiSeasonOpenMonth;
            config.SkiSeasonOpenDay = clock.SkiSeasonOpenDay;
            config.SkiSeasonCloseMonth = clock.SkiSeasonCloseMonth;
            config.SkiSeasonCloseDay = clock.SkiSeasonCloseDay;
            // Minutes of a day; a larger value (from a save, not the clamped scene
            // file) must not wrap into a plausible second when multiplied.
            config.LiftsOpenSecond = std::min(clock.LiftsOpenMinute, 1440u) * 60;
            config.LiftsCloseSecond = std::min(clock.LiftsCloseMinute, 1440u) * 60;
            return config;
        }

        u64 RateOf(const KestrelClockComponent& clock, u32 speed) noexcept
        {
            switch (speed)
            {
                case 1:
                    return clock.Speed1Rate;
                case 2:
                    return clock.Speed2Rate;
                case 3:
                    return clock.Speed3Rate;
                case 4:
                    return clock.Speed4Rate;
                case 5:
                    return clock.Speed5Rate;
                case kWatchSpeed:
                    return kWatchRate;
                default:
                    return 0;
            }
        }

        namespace
        {
            // The speed the world is shown at; 0 in an advance.
            u32 ShownSpeed(const KestrelClockComponent& clock) noexcept
            {
                const KestrelClockPacing& pacing = clock.Pacing;
                // A host that drives the clock decides the pace, in an advance too.
                if (clock.Rate.DrivePace != kDriveOwnPace)
                    return clock.Rate.DrivePace == kDriveLevelPace ? clock.Rate.DriveLevel : 0;
                if (pacing.Advancing)
                    return 0;
                return pacing.Speed != 0 ? pacing.Speed : pacing.LastRunningSpeed;
            }
        } // namespace

        bool IsWatching(const KestrelClockComponent& clock) noexcept
        {
            return ShownSpeed(clock) == kWatchSpeed;
        }

        bool LooksAhead(const KestrelClockComponent& clock) noexcept
        {
            constexpr u64 kLongTick = 5; // real seconds
            const u64 rate = RateOf(clock, ShownSpeed(clock));
            return rate > 0 && clock.TickSeconds >= kLongTick * rate;
        }

        u64 Now(const Scene& scene)
        {
            const KestrelClockComponent* clock = Find(scene);
            return clock ? clock->State.Now : 0;
        }
    } // namespace Clock

    void RegisterClock(GameModuleRegistry& registry)
    {
        registry.SetSaveGameSerializer<KestrelClockComponent>(&SerializeClockSaveGame);
        registry.SetRestorePresentation(&RestoreClockPresentation);
        registry.SetLoadPresentation(&LoadClockPresentation);

        // Game thread, unmarked: Ensure may add a component, which no parallel system
        // may do. It reads the simulation channel so the simulation entity exists.
        auto clockSystem = registry.AddSystem(std::string(Clock::kClockSystem), &ClockSystem);
        clockSystem
            .Reads(Simulation::kSimulationChannel)
            .Writes(Clock::kClockChannel);
        // Two listeners may write one channel (the weather's, also written by the
        // snowpack's autumn): the system declares it once.
        std::vector<std::string> declared;
        const auto declare = [&](std::string channel)
        {
            if (std::ranges::find(declared, channel) != declared.end())
                return;
            clockSystem.Writes(channel);
            declared.push_back(std::move(channel));
        };
        for (const Clock::SceneListener& listener : Clock::ListenerRegistry())
        {
            for (const std::string_view channel : listener.Writes)
                declare(std::string(channel));
            for (const RngDomain domain : listener.RngDomains)
                declare(Simulation::RngChannel(domain));
        }
        // Presentation only: it writes the state view and the engine's
        // TimeOfDayComponent, and no simulation system reads either.
        registry.AddSystem(std::string(Clock::kPresentationSystem), &PresentClockSystem)
            .Before("Scripts") // The managed HUD reads the clock published for this tick.
            .Reads(Clock::kClockChannel)
            .Reads(Weather::kChannel)
            .Writes(Clock::kPresentationChannel);

        registry.AddCommand<SetSimulationSpeedCommand>(std::string(Clock::kSetSpeedCommand), &ValidateSetSpeed, &ApplySetSpeed);
        registry.AddCommand<AdvanceToCommand>(std::string(Clock::kAdvanceToCommand), &ValidateAdvanceTo, &ApplyAdvanceTo);

        registry.AddStateView({ std::string(Clock::kView),
                                {
                                    { std::string(Clock::kViewNow), GameViewColumnType::U64 },
                                    { std::string(Clock::kViewYear), GameViewColumnType::I32 },
                                    { std::string(Clock::kViewMonth), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewDay), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewDayOfYear), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewSecondOfDay), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewSeason), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewPhase), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewSpeed), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewLastRunningSpeed), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewMaxSpeed), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewAdvancing), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewAdvanceSpeed), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewAdvanceTarget), GameViewColumnType::U64 },
                                    { std::string(Clock::kViewAdvanceStopMask), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewDefaultStopMask), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewStopReason), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewStopClass), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewStopCode), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewStopAt), GameViewColumnType::U64 },
                                    { std::string(Clock::kViewStopDue), GameViewColumnType::U64 },
                                    { std::string(Clock::kViewTargetRate), GameViewColumnType::F32 },
                                    { std::string(Clock::kViewAchievedRate), GameViewColumnType::F32 },
                                    { std::string(Clock::kViewSaturated), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewTickSeconds), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewStartYear), GameViewColumnType::I32 },
                                    { std::string(Clock::kViewStartMonth), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewStartDay), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewLiftsOpenSecond), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewSeasonOpenMonth), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewSeasonOpenDay), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewSeasonCloseMonth), GameViewColumnType::U32 },
                                    { std::string(Clock::kViewSeasonCloseDay), GameViewColumnType::U32 },
                                } });
    }
} // namespace Kestrel
