#pragma once

// When each piste is open (#2294). A piste follows the lifts until the player gives it hours of its
// own (Kestrel.SetPisteHours, the bar in its panel). Outside them nobody new starts down; whoever is
// on it finishes it.
//
// Hours belong to the construction record, which a piste keeps when it is edited, split by a junction
// or joined by another one. So the older piste keeps its hours and a new one starts without any.
// Where another piste that is open joins it, the part below the junction stays open for those who
// come from there.

#include "Kestrel/Network/KestrelPisteNetwork.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace OloEngine
{
    class CanonicalHasher;
    class FArchive;
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel
{
    struct CalendarConfig;
} // namespace Kestrel

namespace Kestrel::PisteHours
{
    inline constexpr std::string_view kSetCommand = "Kestrel.SetPisteHours";
    inline constexpr u32 kStepMinutes = 15;      // what a grip of the bar moves by
    inline constexpr u32 kMinutesPerDay = 1'440;
    inline constexpr u32 kFollowsLifts = 0xFFFF; // an end the player did not set: it moves with the lifts' hours
    inline constexpr u32 kNever = ~0u;

    // The hours the player gave one piste, in minutes of the day. At least one end is set.
    struct Row
    {
        u64 Record = 0; // construction record
        u32 Opens = kFollowsLifts;
        u32 Closes = kFollowsLifts;
        auto operator==(const Row&) const -> bool = default;
    };

    // Both ends, in minutes of the day, or kFollowsLifts. An end at the lifts' own hour follows them.
    struct SetCommand
    {
        u64 Record = 0;
        u32 Opens = kFollowsLifts;
        u32 Closes = kFollowsLifts;
    };
    static_assert(sizeof(SetCommand) == 16);

    // A piste's day with the lifts' hours filled in, in seconds of the day.
    struct Day
    {
        u32 Opens = 0;
        u32 Closes = 0;
        bool OwnOpens = false; // the player's, not the lifts'
        bool OwnCloses = false;
    };

    enum class State : u8
    {
        Open,
        OpensLater,     // today
        ClosedForToday,
    };

    // A ski segment of a piste with hours of its own, at one instant.
    struct Window
    {
        bool Open = true;
        // Second of the day from which nobody new starts down, or kNever: it is open until the lifts'
        // day is over. Of an open one only.
        u32 Closes = kNever;
        // Second of the day it opens at, or kNever: not again today. Of a closed one only.
        u32 Opens = kNever;
    };

    // The pistes with hours of their own, by record. Empty for most resorts.
    [[nodiscard]] const OloEngine::TArray<Row>& RowsOf(const OloEngine::Scene& scene);
    [[nodiscard]] Day DayOf(const OloEngine::Scene& scene, u64 record);
    [[nodiscard]] State StateAt(const Day& day, u64 at);

    // Every ski segment of a present piste with its own hours; any other follows the lifts. A piste that opens
    // within `ahead` seconds counts as open. `isOpen`: whether guests may use a segment but for its hours.
    [[nodiscard]] std::map<PisteNetwork::Id, Window> WindowsAt(const OloEngine::Scene& scene, const PisteNetwork::Network& network, u64 at,
                                                               const PisteNetwork::AvailabilityProvider& isOpen, u32 ahead = 0);
    // The segments that are shut by their hours now: what signs and the marks on the snow show.
    [[nodiscard]] std::map<PisteNetwork::Id, Window> ShutNow(const OloEngine::Scene& scene, const PisteNetwork::Network& network,
                                                             const PisteNetwork::AvailabilityProvider& isOpen);
    // Changes with every set of pistes that is open at `at`, and with their hours. 0 without hours.
    [[nodiscard]] u64 KeyAt(const OloEngine::Scene& scene, u64 at, u32 ahead = 0);
    // The next instant after `at` at which a piste with hours of its own opens or closes, or the
    // largest number without one.
    [[nodiscard]] u64 NextChange(const OloEngine::Scene& scene, u64 at);

    // First and last minute of the day with daylight (the end of civil twilight); nothing without a place on earth.
    struct Daylight
    {
        u32 From = 0;
        u32 Until = 0;
    };
    [[nodiscard]] std::optional<Daylight> DaylightOf(const OloEngine::Scene& scene, u64 at);

    // "Opens at 08:30." or "Closed for today."; empty while it is open and out of season.
    [[nodiscard]] std::string Describe(const OloEngine::Scene& scene, u64 record, u64 at);
    // What is odd about hours the player set: open without a lift, or in the dark. Empty for none.
    [[nodiscard]] std::string HintFor(const Day& day, const CalendarConfig& config, const std::optional<Daylight>& light);
    [[nodiscard]] std::string Hint(const OloEngine::Scene& scene, u64 record, u64 at);
    // The same for a piste of the network that is open but for its hours; empty for any other.
    [[nodiscard]] std::string Describe(const OloEngine::Scene& scene, const PisteNetwork::NamedPiste& piste, u64 at);
    // Changes whenever one of those sentences does.
    [[nodiscard]] u64 TextKeyAt(const OloEngine::Scene& scene, u64 at);
    // "08:30" for a minute of the day.
    [[nodiscard]] std::string TimeText(u32 minute);

    // The front of the piste network's save block.
    void Serialize(OloEngine::FArchive& archive, OloEngine::TArray<Row>& rows);
    void Digest(const OloEngine::Scene& scene, OloEngine::CanonicalHasher& hasher);
    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::PisteHours
