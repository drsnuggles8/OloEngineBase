#pragma once

// How guests come to the start valley and leave it (issue #2209): the coaches'
// timetable, the ground people walk on and how long each way takes.
//
//   A road runs through the valley. Guests come by post coach, or on foot from the
//   village, walk to a valley station and in the end go back the same way. Coaches
//   run every day to a fixed timetable; on a busy day more of them come, so nobody
//   stays behind for want of a seat (the guests count the seats:
//   KestrelGuestsComponent::Coaches).
//
//   A way on foot follows the flattest ground from one place to the other. Its time
//   comes from the parcel's authored heights, not from what the player graded, so it
//   is the same for the whole game and after every load. Whole centimetres and tenths
//   of a second: the same on every machine (G-17).
//
// Only the start valley has places to come from (Of). On every other network guests
// begin and end their day at their access node, as before.
//
// Every number is an EXP-05 placeholder tunable. The contract is in
// OloEditor/KestrelProject/docs/gameplay/guests.md (section "The way in and out").

#include "Kestrel/Arrival/KestrelValleyPlaces.h"
#include "Kestrel/Time/KestrelCalendar.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

namespace OloEngine
{
    class Scene;
}

namespace Kestrel
{
    struct KestrelConstructionComponent;
}

namespace Kestrel::Construction
{
    struct Record;
}

namespace Kestrel::Arrival
{
    using Point = PisteNetwork::Point;

    namespace Tuning
    {
        // The farthest valley station guests walk to from the coach stop.
        inline constexpr u32 kWalkLimitSeconds = 15 * 60;
        // Of every hundred guests, those who live or stay in the village.
        inline constexpr u32 kVillagePercent = 40;
        inline constexpr u32 kCoachSeats = 29;
        // Between the edge of the map and the stop, either way: 2 km of mountain road at 25 km/h.
        inline constexpr u32 kRideSeconds = 5 * 60;
        // The first coach is at the stop this long before the lifts open, the others
        // follow at this interval, and each stands for this long.
        inline constexpr u32 kFirstBefore = 15 * 60;
        inline constexpr u32 kEverySeconds = 20 * 60;
        inline constexpr u32 kStandSeconds = 5 * 60;
        // No ordinary coach leaves later than this before the lifts close: the next one
        // comes when they have closed and waits for everybody who still comes down.
        inline constexpr u32 kLastOrdinaryBefore = 10 * 60;
        inline constexpr u32 kEveningAfter = 5 * 60;
        inline constexpr u32 kEveningLeavesAfter = 45 * 60;
        // The last passenger is out this long after the coach has stopped, and has the
        // skis from its roof this much later.
        inline constexpr u32 kAlightSeconds = 60;
        inline constexpr u32 kSkisSeconds = 60;
        // At the ticket office, and how much longer the way past it may be.
        inline constexpr u32 kPaySeconds = 60;
        inline constexpr u32 kDetourSeconds = 5 * 60;
        // Somebody who reaches the stop this late still catches the coach.
        inline constexpr u32 kBoardSeconds = 20;
        // Several coaches drive one behind the other: the last is off the map this long
        // after the first.
        inline constexpr u32 kConvoySeconds = 20;
        // Nobody sets off from the village earlier than this before the lifts open.
        inline constexpr u32 kEarliestWalkBefore = 25 * 60;
        // A rescue sled, centimetres a second.
        inline constexpr u32 kSledSpeed = 500;
        // Whoever is still on the mountain this long before midnight is fetched by staff.
        inline constexpr u32 kFetchBefore = 90 * 60;
    } // namespace Tuning

    // A place as one number, so that a guest's record can hold it. Never 0 on the map.
    [[nodiscard]] constexpr u64 Pack(Point point)
    {
        return (static_cast<u64>(static_cast<u32>(point.X) ^ 0x8000'0000u) << 32) | (static_cast<u32>(point.Z) ^ 0x8000'0000u);
    }
    [[nodiscard]] constexpr Point Unpack(u64 packed)
    {
        return { static_cast<i32>(static_cast<u32>(packed >> 32) ^ 0x8000'0000u), static_cast<i32>(static_cast<u32>(packed) ^ 0x8000'0000u) };
    }

    // The village house a guest comes from and goes back to. The place is its middle:
    // people are inside it before they step out of its door.
    [[nodiscard]] constexpr const Places::House& HouseOf(u64 guest)
    {
        return Places::kHouses[guest % Places::kHouses.size()];
    }

    // ── The timetable ───────────────────────────────────────────────────────

    // One run of the coaches, named by the second it stops.
    struct Run
    {
        u64 At = 0;
        u64 Leaves = 0;

        // When it comes over the edge of the map, and when the last of its coaches has gone over it.
        [[nodiscard]] u64 Enters() const
        {
            return At - Tuning::kRideSeconds;
        }
        [[nodiscard]] u64 Gone() const
        {
            return Leaves + Tuning::kRideSeconds + Tuning::kConvoySeconds;
        }
    };

    // The runs of the day that begins at `dayStart`, in order. No two are at the stop at once.
    [[nodiscard]] OloEngine::TArray<Run> RunsOf(u64 dayStart, const CalendarConfig& config);
    // The first run that enters, or leaves, at or after `from`.
    [[nodiscard]] std::optional<Run> NextEntering(u64 from, const CalendarConfig& config);
    [[nodiscard]] std::optional<Run> NextLeaving(u64 from, const CalendarConfig& config);
    // The run that stops at `at`.
    [[nodiscard]] std::optional<Run> RunAt(u64 at, const CalendarConfig& config);

    // From this second of the day on, guests decide to come: one interval before the
    // first coach enters, so that it is no fuller than the others.
    [[nodiscard]] u32 DecidingFrom(const CalendarConfig& config);

    // ── Ways on foot ────────────────────────────────────────────────────────

    // The valley's walking ground, shared by copies of the world.
    struct Valley;

    using HeightAt = std::function<std::optional<f32>(glm::vec2 metres)>;
    // From any height function (the tests' plane); null when there is no ground at the stop.
    [[nodiscard]] std::shared_ptr<const Valley> ReadValley(const HeightAt& height);

    // Reads the start valley's ground once its terrain is there. Nothing for other sites.
    void Prepare(const OloEngine::Scene& scene, KestrelConstructionComponent& site);
    void Prepare(OloEngine::Scene& scene);
    // The same before the first step after a load, for the clock, which asks when something is due,
    // and for the picture: ground that cannot be read yet is no error, the next step asks again.
    void PrepareIfReadable(OloEngine::Scene& scene);
    // Null where guests have no place to come from.
    [[nodiscard]] const Valley* Of(const OloEngine::Scene& scene);
    [[nodiscard]] const Valley* Of(const KestrelConstructionComponent* site);

    // Seconds on foot with the skis on the shoulder, or nothing when there is no way
    // people walk (steeper than 30 %, or farther than any of them goes).
    [[nodiscard]] std::optional<u32> WalkSeconds(const Valley& valley, Point from, Point to);
    // The same way as points, both ends included; empty when there is none.
    void Way(const Valley& valley, Point from, Point to, OloEngine::TArray<Point>& out);

    // Whether guests come to `node` on foot: a lift's valley station, or an access node,
    // within kWalkLimitSeconds of the coach stop.
    [[nodiscard]] bool OnFoot(const Valley& valley, const PisteNetwork::Network& network, const PisteNetwork::Node& node);

    // The open ticket office to pass on the way from `from` to `station`, or nothing when
    // none is worth the detour. The point is in front of its door.
    // Where guests reach a building: one door, on the side of the coach stop. Whoever comes from the village walks round to it.
    [[nodiscard]] Point DoorOf(const Construction::Record& record);
    [[nodiscard]] std::optional<Point> OfficeOnTheWay(const OloEngine::Scene& scene, const Valley& valley, Point from, Point station);
    inline constexpr std::string_view kTicketOffice = "kestrel.building.ticket_office";

    // A sled from `from` straight down to `station`.
    [[nodiscard]] u32 SledSeconds(Point from, Point station);

    // The longest a guest needs from deciding to come until it stands at a station
    // `walk` seconds from the stop, however its coach falls.
    [[nodiscard]] constexpr u32 LongestWayIn(u32 walk)
    {
        return Tuning::kEverySeconds + Tuning::kRideSeconds + Tuning::kAlightSeconds + Tuning::kSkisSeconds + Tuning::kPaySeconds +
               Tuning::kDetourSeconds + walk;
    }

    // Whether a building's box, absolute metres, would stand on the road, on the coaches'
    // turning circle or on a house of the village.
    [[nodiscard]] bool Blocks(glm::vec2 center, glm::vec2 size);
    // Where the forest is open for the road, the stop and the houses: lines of absolute
    // metres and half their width.
    void ForEachOpening(const std::function<void(std::span<const glm::vec2> line, f32 halfWidth)>& visit);
    // Half the width of ground that belongs to the road, metres.
    inline constexpr f32 kRoadReach = 4.5f;
    inline constexpr f32 kStopReach = 26.0f;
    inline constexpr f32 kHouseReach = 9.0f;
    inline constexpr f32 kChurchReach = 14.0f;
} // namespace Kestrel::Arrival
