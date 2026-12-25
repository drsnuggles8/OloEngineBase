#include "OloEnginePCH.h"

#include "Kestrel/Weather/KestrelWeatherSource.h"

#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Weather/KestrelWeather.h"

namespace Kestrel::Weather
{
    using namespace OloEngine;

    OpenedDay ClimateSource::OpenDay(const DayInputs& inputs) const
    {
        const auto& date = inputs.Date;
        return { Climate::GenerateDay(inputs.Normals, date.Month - 1, Calendar::DaysInMonth(date.Year, date.Month), inputs.Previous,
                                      date.Day != 1, StartsClimateYear(date), inputs.Rolls),
                 {} };
    }

    OpenedDay HistorySource::OpenDay(const DayInputs& inputs) const
    {
        const auto& date = inputs.Date;
        const auto measured = m_History.MeasuredOn(date);
        return { Climate::CompleteDay(inputs.Normals, date.Month - 1, Calendar::DaysInMonth(date.Year, date.Month), inputs.Previous,
                                      date.Day != 1, inputs.Rolls, measured),
                 measured };
    }
} // namespace Kestrel::Weather
