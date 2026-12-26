#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Scene/ComponentReflection.h"

#include <array>
#include <optional>

namespace Kestrel::Lifts
{
    inline constexpr u32 kMaxLifts = 4'096;

    // One interchangeable operator per eligible lift, in segment ID order.
    // These are derived from the contracts below, never a second save authority.
    struct OperatorRoster
    {
        u64 Construction = 0;
        u64 Network = 0;
        u64 Content = 0;
        i64 HourlyWage = 0;
        u32 Hired = 0;
        bool Valid = false;
    };

    // How well a rider boards (G-07). The Kestrel.Lifts view publishes a queue's
    // beginners and intermediates; the rest are experts.
    enum class Skill : u8
    {
        Beginner,
        Intermediate,
        Expert,
        Count,
    };
    inline constexpr u32 kSkillCount = static_cast<u32>(Skill::Count);

    // One rider in a queue (Since: the simulated second it joined) or on the
    // line (Since: the simulated second it arrives at the top station).
    struct Rider
    {
        u64 Id = 0;
        u64 Since = 0;
        Skill Level = Skill::Expert;
        u64 Boarded = 0; // on the line: the second its carrier passed the loading point
    };

    // A rider whose ID has this bit set is a guest (#1745): the lift hands it back
    // (Handoff) when it reaches the top or leaves the queue. The test rider
    // source counts its IDs up from 1 and never reaches it.
    inline constexpr u64 kGuestRiderBit = 1ull << 63;

    // How a guest rider left the lift's hands.
    enum class HandoffKind : u8
    {
        Delivered,  // clear of the top station at At
        TurnedAway, // the queue was turned away at At (a shut gate); the rider is at the bottom
        // Reserved for #2015 (D-19): a rider who fell off a surface lift, at the
        // bottom station at At. The lifts never produce it yet; the guest's next
        // move after a fall is its own choice, made where this kind is handled.
        Fell,
    };

    // One guest rider handed back to the guests, in the order the lift released them.
    struct Handoff
    {
        u64 Rider = 0;
        u64 Lift = 0;
        u64 At = 0;
        HandoffKind Kind = HandoffKind::Delivered;
        u64 Boarded = 0; // Delivered: when it got on, so its wait ends there whatever became of the ride
    };

    // A LiftType's machine, derived from its definition (Lifts::MachineOf).
    struct Machine
    {
        bool Aerial = false;
        u32 CarrierCapacity = 1;
        u32 IntervalMs = 1; // between carriers at the loading point
        u32 RatedPerHour = 0;
        std::array<u32, kSkillCount> LoadingPercent{ 100, 100, 100 };
        i64 EnergyPerHour = 0;      // minor units
        i64 MaintenancePerHour = 0; // minor units
        u32 RopeSpeedMm = 1'000;    // millimetres per second
        u32 UnloadSeconds = 0;      // to get clear of the top station
        u32 PowerWatts = 0;         // the drive's electrical power
        // Gusts across the line, in millimetres a second, from which it runs slower and
        // from which it stops (#1864), and its speed in between in percent.
        u32 SlowWind = ~0u;
        u32 StopWind = ~0u;
        u32 SlowPercent = 100;
    };

    // The strongest gust of one day across a lift's line, and what it was worked out from
    // (LiftWind::GustAt).
    struct WindToday
    {
        u64 DayStart = 0;
        u64 Network = 0;
        u64 Terrain = 0;
        u32 ValleyGust = 0; // the floats' bits
        u32 SummitGust = 0;
        u8 Direction = 0;
        u32 Strongest = 0; // millimetres a second

        [[nodiscard]] bool SameDay(const WindToday& other) const
        {
            return DayStart == other.DayStart && Network == other.Network && Terrain == other.Terrain && ValleyGust == other.ValleyGust &&
                   SummitGust == other.SummitGust && Direction == other.Direction;
        }
    };

    // Riders boarded in one simulated minute: the actual-throughput window.
    struct MinuteCount
    {
        u64 Minute = 0; // simulated second / 60
        u32 Riders = 0;
    };

    // A construction object's build second, for the lift view.
    struct BuiltRecord
    {
        u64 Object = 0;
        u64 BuiltAt = 0;
    };

    // One operated lift (issue #1743). Id is the lift's directed segment in the
    // piste network; Type the LiftType definition's stable ID. Everything here is
    // authoritative state: saved, digested and changed only by the lift commands
    // and the lift clock listener (KestrelLifts.h).
    struct Lift
    {
        u64 Id = 0;
        OloEngine::FString Type;
        u64 ConstructionObject = 0;
        u32 LengthMetres = 0;
        u32 RiseMetres = 0;
        u64 RegisteredAt = 0;

        // The test rider source (Kestrel.Test.SetLiftDemand), riders per hour
        // and the beginner and intermediate shares in percent; experts are the rest.
        u32 DemandPerHour = 0;
        u32 BeginnerPercent = 0;
        u32 IntermediatePercent = 0;
        // Owed fractions of a rider per skill, in rider x 360 000 units
        // (3 600 seconds x 100 percent), so demand never drifts.
        std::array<u64, kSkillCount> DemandCredit{};

        // Its speed in percent of the type's: less in strong wind (#1864). Carriers and
        // riders' arrivals are already at this speed.
        u32 SpeedPercent = 100;
        // Milliseconds since the last carrier passed the loading point.
        u32 CarrierPhaseMs = 0;
        // The lift's loading credit in percent of a seat (G-07): each offered seat
        // adds the front rider's loading share, a whole seat boards it. The
        // remainder carries to the next rider, so each skill's share holds exactly
        // over time rather than rounding to whole seats per rider.
        u32 LoadCredit = 0;
        // The seat the front of the queue was offered first and missed: the simulated
        // millisecond its carrier passed (0: it missed none) and its place on the
        // carrier. The guest stands by the boarding mark from then on.
        u64 FrontOfferedMs = 0;
        u32 FrontOfferedSeat = 0;

        // FIFO queues, consumed from their Head.
        OloEngine::TArray<Rider> Queue;
        u32 QueueHead = 0;
        OloEngine::TArray<Rider> Line;
        u32 LineHead = 0;

        // Running cost owed below one minor unit, in minor-unit seconds (< 3 600).
        u64 EnergyRemainder = 0;
        u64 MaintenanceRemainder = 0;

        // Since 00:00 today (reset by the Day event).
        u64 BoardedToday = 0;
        u64 DeliveredToday = 0;
        u64 TurnedAwayToday = 0;
        u64 SeatsOfferedToday = 0;
        u64 SeatsMissedToday = 0;
        u64 WaitSecondsToday = 0;
        i64 CostToday = 0;

        // Boardings in the minutes of the last hour that had any, oldest first.
        OloEngine::TArray<MinuteCount> RecentMinutes;

        // Derived, not saved or digested: the queue's riders per skill (kept as
        // riders join, board and leave; rebuilt on load), and the machine read
        // from the content whose fingerprint is CachedContent.
        std::array<u32, kSkillCount> Queued{};
        // This part of the clock's tick only (Lifts::RunTo): whether the lift takes its
        // queue up, whether it does so after hours, and when its last rider came off.
        bool Serving = false;
        bool Finishing = false;
        u64 LastArrival = 0;
        mutable u32 OperatorSlot = 0; // one-based in the resort pool, zero if uncovered
        mutable std::optional<Machine> CachedMachine;
        mutable std::optional<u64> CachedContent;
        mutable std::optional<WindToday> Wind;
        // Seconds this lift has cost its rate since the world was made, for the First
        // Business audit: a count the ledger never sees. A load starts it at zero, and
        // the audit's runs load nothing.
        u64 CostedSeconds = 0;

        [[nodiscard]] u32 QueueLength() const
        {
            return static_cast<u32>(Queue.Num()) - QueueHead;
        }
        [[nodiscard]] u32 OnLine() const
        {
            return static_cast<u32>(Line.Num()) - LineHead;
        }
    };

    // The clock tick the lifts are in the middle of (Lifts::RunTo). It is over, and all
    // of this empty, whenever anything but the clock's listeners looks.
    struct TickRun
    {
        bool Open = false;
        u64 Start = 0;
        u64 End = 0;
        u64 At = 0; // the second the lifts have run to
        // The part of the tick that lies in one operating phase.
        u64 PartStart = 0;
        u64 PartEnd = 0;
        u32 Serving = 0; // lifts that take their queue up in it
        // Minor units owed so far, posted when the tick ends.
        i64 Wages = 0;
        i64 Energy = 0;
        i64 Maintenance = 0;
    };

    // Required hires real operators. Only the explicit test command bypasses it.
    enum class StaffingPolicy : u8
    {
        Required,
        FixtureSatisfied,
    };
} // namespace Kestrel::Lifts

namespace OloEngine
{
    template<>
    struct TIsTriviallyRelocatable<Kestrel::Lifts::Lift>
    {
        using Record = Kestrel::Lifts::Lift;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::Type)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Queue)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Line)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RecentMinutes)>;
    };
} // namespace OloEngine

namespace Kestrel
{
    // The world's operated lifts (issue #1743). One per scene, on the world
    // entity (Lifts::Ensure creates it on the first registration). Everything is
    // runtime state, saved with a save-game and covered by the state digest; only
    // the lift commands and the lift clock listener change it.
    struct KestrelLiftsComponent
    {
        // Every registered lift, sorted by Id.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Lifts::Lift> Operated;

        OLO_SERIALIZE(Skip)
        Lifts::StaffingPolicy Staffing = Lifts::StaffingPolicy::Required;

        // Resort shift contracts. The limit survives fixture mode. Fractional
        // wages follow the resort even if its last lift is removed.
        OLO_SERIALIZE(Skip)
        u32 OperatorLimit = Lifts::kMaxLifts;
        OLO_SERIALIZE(Skip)
        u64 WageRemainder = 0;
        OLO_SERIALIZE(Skip)
        i64 UnpostedWages = 0;
        OLO_SERIALIZE(Skip)
        bool WageErrorReported = false;
        OLO_SERIALIZE(Skip)
        mutable Lifts::OperatorRoster Roster;
        // Seconds paid operators have worked, all lifts together: the audit's count,
        // neither saved nor digested (Lift::CostedSeconds).
        OLO_SERIALIZE(Skip)
        u64 OperatorSeconds = 0;

        // G-07's skill disruption: beginners and intermediates miss seats. The
        // player may switch it off; on is the designed default.
        OLO_SERIALIZE(Skip)
        bool LoadingDisruption = true;

        // The next ID the test rider source gives a rider.
        OLO_SERIALIZE(Skip)
        u64 NextTestRider = 1;

        // Guest riders the lifts released (#1745), taken by the guests' clock
        // listener at the second they are released. Never holds anything between
        // ticks, so it is neither saved nor digested.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Lifts::Handoff> GuestHandoffs;
        // The same goes for the tick itself (#2191).
        OLO_SERIALIZE(Skip)
        Lifts::TickRun Tick;

        // Running cost the ledger refused, by account, retried every tick (minor units).
        OLO_SERIALIZE(Skip)
        i64 UnpostedEnergy = 0;
        OLO_SERIALIZE(Skip)
        i64 UnpostedMaintenance = 0;

        // Changes with every change above. Not saved and not part of the state:
        // it tells the view publisher whether to publish again.
        OLO_SERIALIZE(Skip)
        u64 Revision = 0;

        // The publisher's bookkeeping: what the Kestrel.Lifts view was last
        // published from. A lift's state also follows the clock and the
        // construction lifecycle, so their changes publish again too.
        OLO_SERIALIZE(Skip)
        u64 PublishedRevision = ~0ull;
        OLO_SERIALIZE(Skip)
        u64 PublishedNow = ~0ull;
        OLO_SERIALIZE(Skip)
        u64 PublishedConstruction = ~0ull;

        // The piste network's revision and the content fingerprint the view was
        // last published with: a gate can shut, or a machine change, without the
        // clock moving (a network edit or a content reload while paused).
        OLO_SERIALIZE(Skip)
        u64 PublishedNetwork = ~0ull;
        OLO_SERIALIZE(Skip)
        u64 PublishedContent = ~0ull;
        OLO_SERIALIZE(Skip)
        u8 PublishedPhase = 0xFF;

        // The construction objects' build seconds, by ID, for the view, and the
        // construction revision they were read at.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Lifts::BuiltRecord> BuiltAtCache;
        OLO_SERIALIZE(Skip)
        u64 BuiltAtRevision = ~0ull;

        // Whether a refusal was already logged: each error is said once per
        // occurrence, not every tick. Not state.
        OLO_SERIALIZE(Skip)
        bool EnergyErrorReported = false;
        OLO_SERIALIZE(Skip)
        bool MaintenanceErrorReported = false;
        OLO_SERIALIZE(Skip)
        bool PhaseErrorReported = false;
        OLO_SERIALIZE(Skip)
        bool ViewErrorReported = false;
    };
} // namespace Kestrel
