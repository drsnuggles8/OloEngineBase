#pragma once

// Where the guests are, where they are going and why a lift queue forms (issue
// #1861): one reading of authoritative state for the Guests overlay, the text under
// the pointer and the lift panel's queue section, so they cannot disagree (AUD-14). Presentation only (G-17): every function takes a const
// scene, nothing here is saved or digested, and nothing here is a command.
//
// The numbers:
//   skiers on a run     the guests skiing it now (KestrelGuestsComponent::Occupancy);
//   guests an hour      each skier on it passes once per its own run time, so
//                       sum(3600 / run seconds): the rate the run carries now;
//   a lift's queue      what its Kestrel.Lifts row, which the HUD reads, is published from;
//   on their way        guests who chose the lift and have not joined its queue.
//
// The bands below are inspection aids, not rules. The two that are rules are read
// from where the rule lives: a run at its capacity is one guests avoid and complain
// about, and a wait past Guests::Tuning::kToleratedWaitSeconds costs mood.
// The contract is in OloEditor/KestrelProject/docs/gameplay/guests.md ("Flow overlay").

#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Terrain/TerrainDataOverlay.h"

#include <glm/glm.hpp>

#include <array>
#include <optional>
#include <string>

namespace OloEngine
{
    class CanonicalHasher;
    class Scene;
} // namespace OloEngine

namespace Kestrel::GuestFlow
{
    inline constexpr u32 kToleratedWaitMinutes = Guests::Tuning::kToleratedWaitSeconds / 60;
    // Percent of the skiers a run holds comfortably (its capacity).
    inline constexpr u32 kSomePercent = 10;
    inline constexpr u32 kBusyPercent = 40;
    // Guests an hour from which the arrows stand closer together.
    inline constexpr u32 kMediumFlow = 300;
    inline constexpr u32 kStrongFlow = 900;
    // Below this share of missed seats, loading is not what holds a lift back.
    inline constexpr u32 kSlowLoadingPercent = 5;
    // How far back a queue's arrivals and boardings are counted, and the arrivals per hundred
    // boardings below which the queue is clearing. Guests who ride and queue again keep a busy
    // lift near 100, so a queue that only wavers keeps one explanation.
    inline constexpr u32 kTrendMinutes = 5;
    inline constexpr u32 kClearingPercent = 80;

    enum class Crowding : u8
    {
        Quiet,
        Some,
        Busy,
        Full // at or over what the run holds comfortably: guests avoid it
    };

    struct RunFlow
    {
        u64 Segment = 0;
        u32 Skiers = 0;
        u32 Capacity = 0; // 0 = unlimited
        u32 PerHour = 0;
        bool Open = false;
    };

    // Why a lift's queue is what it is.
    enum class QueueReason : u8
    {
        None,       // nobody waits
        Accepted,   // the wait is one guests accept
        Full,       // the wait is long and the lift fills every seat
        Loading,    // the same, and less skilled riders miss a share of the seats
        Clearing,   // the wait is long, but clearly fewer joined lately than boarded
        NotServing, // the lift takes no new riders
    };

    // One lift: the figures of its Kestrel.Lifts row, and the guests who chose it.
    struct LiftFlow
    {
        u64 Id = 0;
        u64 Type = 0;
        u64 Construction = 0;
        Lifts::LiftState State = Lifts::LiftState::Stopped;
        Lifts::StopCause Cause = Lifts::StopCause::None;
        u32 Closures = 0; // Construction::Closure bits of its record
        u32 WindKmh = 0;  // Lifts::Status
        u32 Waiting = 0;
        std::array<u32, Lifts::kSkillCount> Skills{}; // of those waiting
        u32 WaitSeconds = 0;                          // Lifts::QueueWaitSeconds
        // Since the start of the minute kTrendMinutes ago, TrendSeconds back:
        u32 TrendSeconds = kTrendMinutes * 60;
        u32 Joined = 0;  // of those waiting
        u32 Boarded = 0; // those who left the queue for a seat
        u32 RatedPerHour = 0;
        u32 ActualPerHour = 0;
        u32 MissedPercent = 0; // of the seats those waiting are offered (Lifts::QueueMissedPercent)
        u32 OnTheirWay = 0;
        // Today's average wait here, if this is the lift that holds everything up (Economy::Outlook, read
        // again each hour, so it does not come and go with the queue); else 0. Not of a lift that stands
        // still for another reason than the hour: that reason comes first.
        u32 BottleneckSeconds = 0;
    };

    struct Reading
    {
        OloEngine::TArray<RunFlow> Runs;   // every ski segment, by ID
        OloEngine::TArray<LiftFlow> Lifts; // every operated lift, by ID
        u32 Guests = 0;                    // on the mountain
        u64 Network = 0;                   // PisteNetwork::RevisionOf
    };

    [[nodiscard]] Reading Read(const OloEngine::Scene& scene);
    // One operated lift and its queue, without who is on their way: no guest is counted.
    [[nodiscard]] LiftFlow ReadQueue(const OloEngine::Scene& scene, const Lifts::Lift& lift);
    // One lift alone, without reading the runs; empty for a lift that is not operated.
    [[nodiscard]] std::optional<LiftFlow> ReadLift(const OloEngine::Scene& scene, u64 lift);

    [[nodiscard]] Crowding CrowdingOf(const RunFlow& run);
    // 0 when nobody moves, else 1 to 3: how close together the arrows stand.
    [[nodiscard]] u32 FlowLevel(u32 perHour);
    [[nodiscard]] bool WaitsTooLong(const LiftFlow& lift);
    // 0 without a queue, else 1 to 7: how big the queue's mark is.
    [[nodiscard]] u32 QueueLevel(u32 waiting);
    [[nodiscard]] QueueReason ReasonOf(const LiftFlow& lift);
    // The queue is too long now, and not getting shorter by itself.
    [[nodiscard]] bool QueueStaysLong(const LiftFlow& lift);
    // It held everything up today, and the day is over for it.
    [[nodiscard]] bool HeldEverythingUp(const LiftFlow& lift);

    // In words: why the queue is what it is, and whether the lift holds everything up today; and what
    // helps against either (empty when nothing needs to).
    [[nodiscard]] std::string DescribeQueue(const LiftFlow& lift);
    [[nodiscard]] std::string DescribeRemedy(const LiftFlow& lift);
    // "guests waited 12 min on average", for the lift that holds everything up.
    [[nodiscard]] std::string AverageWaitLine(const LiftFlow& lift);
    // "120 waiting, 14 min"; without the wait for a lift that serves nobody. The words
    // of every place that names a queue.
    [[nodiscard]] std::string QueueLine(u32 waiting, u32 waitSeconds, bool serving);

    // ── The Guests overlay (Overlays::Kind::Guests) ─────────────────────────

    void DescribeOverlay(const OloEngine::Scene& scene, OloEngine::TerrainOverlayLegend& legend, OloEngine::TArray<OloEngine::FString>& notes);
    // The picture of `reading`, which is Read(scene).
    [[nodiscard]] bool BuildOverlay(const OloEngine::Scene& scene, const Reading& reading, OloEngine::TerrainOverlayField& field, u64& terrain,
                                    std::string& reason);
    // What the picture is drawn from: its classes and levels, not the numbers behind
    // them, so a queue one longer does not redraw a mountain.
    void HashOverlay(const OloEngine::Scene& scene, OloEngine::CanonicalHasher& hash);

    // A picture stays on screen for a few seconds while the guests move on, so what is under the
    // pointer comes from the reading it was drawn from (`picture`), and the numbers from now. After
    // an edit of the network nothing is, until the next picture; nor is a lift demolished since.

    // The run or lift drawn on top at a point (absolute metres; its height is ignored) in two
    // lines, what it is with how many guests, then its flow. Empty where nothing is drawn.
    [[nodiscard]] std::string DescribeAt(const OloEngine::Scene& scene, const Reading& picture, const glm::vec3& absolute);
    // The lift whose queue or line is drawn at the point, or 0: from strategy distance its
    // queue's mark is what a player can click, not its station.
    [[nodiscard]] u64 LiftAt(const OloEngine::Scene& scene, const Reading& picture, const glm::vec3& absolute);
} // namespace Kestrel::GuestFlow
