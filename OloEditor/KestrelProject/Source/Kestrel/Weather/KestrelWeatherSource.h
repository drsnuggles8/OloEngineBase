#pragma once

// Where a day's weather comes from (#2184). Weather::OpenDay asks a source for each day. Both
// sources take the same eleven draws of the Kestrel.Weather stream, so choosing one never
// moves another random stream or a later day's draws.
//
// Only the climate source is in use. The choice at the start of a game and its place in the
// save are the second part of #2184.

#include "Kestrel/Weather/KestrelWeatherHistory.h"

#include "OloEngine/Atmosphere/Climate.h"

#include <utility>

namespace Kestrel
{
    struct CalendarDate;
}

namespace Kestrel::Weather
{
    struct DayInputs
    {
        const OloEngine::Climate::RegionalNormals& Normals;
        const CalendarDate& Date;
        const OloEngine::Climate::Day* Previous; // null on a world's first day
        const OloEngine::Climate::DailyRolls& Rolls;
    };

    struct OpenedDay
    {
        OloEngine::Climate::Day Weather;
        // What was measured. Every empty value here came from the climate model.
        OloEngine::Climate::Observation Measured;
    };

    class DaySource
    {
      public:
        virtual ~DaySource() = default;
        [[nodiscard]] virtual OpenedDay OpenDay(const DayInputs& inputs) const = 0;
    };

    // Weather drawn from the region's climate, different for every seed.
    class ClimateSource final : public DaySource
    {
      public:
        [[nodiscard]] OpenedDay OpenDay(const DayInputs& inputs) const override;
    };

    // The weather as it was measured on that date. The climate fills what was not measured,
    // and whole days before and after the record.
    class HistorySource final : public DaySource
    {
      public:
        explicit HistorySource(WeatherHistory history)
            : m_History(std::move(history)) {}

        [[nodiscard]] OpenedDay OpenDay(const DayInputs& inputs) const override;
        [[nodiscard]] const WeatherHistory& History() const
        {
            return m_History;
        }

      private:
        WeatherHistory m_History;
    };
} // namespace Kestrel::Weather
