#pragma once

// The wind a lift meets (#1864): the day's strongest gust across its line, how that gust comes
// and goes over the day, and about how many days a winter it would stop a line.
//
// The wind is the game's own (Weather, Climate::SampleLocal): it grows with altitude, on a ridge and
// on a slope that faces it. Wind from the side counts in full, wind along the line half. The most
// exposed place decides for the whole lift, because one rope pulls all of it.
//
// Everything here is a pure function of the day's weather, the line and the time. A lift keeps no
// memory of the wind, so a save, a load and any game speed give the same stops.
// The rules in words: OloEditor/KestrelProject/docs/gameplay/lifts.md#wind.

#include "Kestrel/Lifts/KestrelLiftsComponent.h"

#include "OloEngine/Atmosphere/Climate.h"
#include "OloEngine/Containers/Array.h"

#include <glm/vec2.hpp>

#include <array>
#include <optional>

namespace OloEngine
{
    class Scene;
}

namespace Kestrel
{
    struct CalendarConfig;
}

namespace Kestrel::LiftWind
{
    // How much of the wind along the line counts; from the side it counts in full (owner's proposal, 2026-12-25).
    inline constexpr f32 kAlongShare = 0.5f;
    // The gusts change every ten minutes, and a lift goes by the strongest of the last hour: it
    // starts again, or gets faster, only when the wind has been lower for that long.
    inline constexpr u32 kStepSeconds = 600;
    inline constexpr u32 kCalmSteps = 6;

    struct Place
    {
        f32 AltitudeMetres = 0.0f;
        OloEngine::Climate::Microclimate Local;
    };

    // A lift's line as the wind sees it.
    struct Line
    {
        OloEngine::TArray<Place> Places;
        glm::vec2 Along{ 0.0f, 1.0f }; // world X/Z, a unit vector
    };

    // The line between two absolute world X/Z points; empty in a world without weather.
    [[nodiscard]] std::optional<Line> ReadLine(const OloEngine::Scene& scene, glm::vec2 from, glm::vec2 to);

    // The share of a wind from this direction (world X/Z, a unit vector) that counts.
    [[nodiscard]] f32 ShareAcross(glm::vec2 along, glm::vec2 wind);

    // The day's strongest gust across the line, in millimetres a second. `wind`: where it blows to, in world X/Z.
    [[nodiscard]] u32 StrongestGust(const Line& line, const OloEngine::Climate::Day& day, const OloEngine::Climate::RegionalNormals& normals,
                                    glm::vec2 wind);

    // How strong the gusts are in the ten minutes that hold `second` of the day, in thousandths of the
    // day's strongest: they grow to a peak at some hour and drop again. No draw: it follows from the day.
    [[nodiscard]] u32 GustShare(const OloEngine::Climate::Day& day, u64 dayStart, u32 second);
    // The strongest of the last hour, within the day.
    [[nodiscard]] u32 RecentGustShare(const OloEngine::Climate::Day& day, u64 dayStart, u32 second);

    // The strongest gust of the hour up to simulated second `at` across an operated lift's line, in
    // millimetres a second. 0 in a world without weather, and on any day but today.
    [[nodiscard]] u32 GustAt(const OloEngine::Scene& scene, const Lifts::Lift& lift, u64 at);

    [[nodiscard]] constexpr u32 KilometresPerHour(u32 millimetresPerSecond)
    {
        return static_cast<u32>((static_cast<u64>(millimetresPerSecond) * 36 + 5'000) / 10'000);
    }
    [[nodiscard]] constexpr u32 MillimetresPerSecond(u32 kilometresPerHour)
    {
        return static_cast<u32>((static_cast<u64>(kilometresPerHour) * 10'000 + 35) / 36);
    }

    // The ski-season days of many winters drawn from the climate, the same for everybody: what a line's
    // stops are estimated from. It holds nothing of the player's own weather to come.
    struct Winters
    {
        struct Day
        {
            f32 ValleyGust = 0.0f; // strongest while the lifts are open, metres a second
            f32 SummitGust = 0.0f;
            u8 Direction = 0;
            u32 Winter = 0;
        };
        OloEngine::TArray<Day> Days;
        u32 Count = 0;
    };
    [[nodiscard]] Winters DrawWinters(const OloEngine::Climate::RegionalNormals& normals, const CalendarConfig& config, u32 count);

    // Days a winter with a stop: the average, and the windiest winter's.
    struct Stops
    {
        f32 Average = 0.0f;
        u32 Most = 0;
    };

    // On how many days a winter a line would stop at `stop` millimetres a second. `winds`: where each of the eight
    // compass directions blows to, in world X/Z.
    [[nodiscard]] Stops StopDays(const Winters& winters, const Line& line, const OloEngine::Climate::RegionalNormals& normals,
                                 const std::array<glm::vec2, 8>& winds, u32 stop);
    // The same for a line in `scene`, from winters it draws once; empty without weather.
    [[nodiscard]] std::optional<Stops> EstimateStopDays(const OloEngine::Scene& scene, glm::vec2 from, glm::vec2 to, u32 stop);
} // namespace Kestrel::LiftWind
