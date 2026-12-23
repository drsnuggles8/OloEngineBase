#pragma once

// The measured daily weather of the Slice Valley's two climate stations (#2184), read from the
// file tools/kestrel-climate/build_history.py writes. Source, licence, period and gaps:
// OloEditor/KestrelProject/docs/validation/weather-history.md.

#include "OloEngine/Atmosphere/Climate.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <array>
#include <filesystem>
#include <optional>
#include <span>
#include <string>

namespace Kestrel
{
    struct CalendarDate;
}

namespace Kestrel::Weather
{
    enum class HistoryStation : u8
    {
        Valley, // Zell am See
        Summit, // Schmittenhöhe
    };

    class WeatherHistory
    {
      public:
        // Empty for a damaged file or one of another version. `reason` then says why.
        [[nodiscard]] static std::optional<WeatherHistory> Parse(std::span<const u8> bytes, std::string& reason);
        [[nodiscard]] static std::optional<WeatherHistory> Load(const std::filesystem::path& file, std::string& reason);

        // All empty on a date outside the record.
        [[nodiscard]] OloEngine::Climate::Observation MeasuredOn(const CalendarDate& date) const;
        // Total snow depth, read by hand at 06 UTC. For comparison with the simulated snow; no
        // weather source uses it.
        [[nodiscard]] std::optional<f32> SnowDepthCm(HistoryStation station, const CalendarDate& date) const;

        [[nodiscard]] u32 Days() const
        {
            return m_Days;
        }
        [[nodiscard]] f32 AltitudeMetres(HistoryStation station) const
        {
            return m_Altitudes[static_cast<sizet>(station)];
        }

      private:
        [[nodiscard]] std::optional<u32> DayIndex(const CalendarDate& date) const;
        [[nodiscard]] std::optional<i32> Value(HistoryStation station, u32 field, u32 day) const;

        OloEngine::TArray<u8> m_Bytes; // the file itself; values are decoded when asked for
        std::array<f32, 2> m_Altitudes{};
        i64 m_FirstDay = 0; // days since 1970-01-01
        u32 m_Days = 0;
    };
} // namespace Kestrel::Weather
