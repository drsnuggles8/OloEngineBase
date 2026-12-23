#include "OloEnginePCH.h"

#include "Kestrel/Weather/KestrelWeatherHistory.h"

#include "Kestrel/Time/KestrelCalendar.h"

#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Core/Hash.h"

#include <bit>
#include <cmath>
#include <format>
#include <string_view>
#include <utility>

namespace Kestrel::Weather
{
    using namespace OloEngine;

    namespace
    {
        // The layout build_history.py writes, little-endian: this header, then per station its
        // archive ID, its altitude and one array per field, then the CRC-32 of all of it.
        constexpr std::string_view kMagic = "KWEATHER";
        constexpr u32 kVersion = 1;
        constexpr u32 kStations = 2;
        constexpr u32 kHeaderBytes = 24;
        constexpr u32 kStationHeaderBytes = 8;
        constexpr u32 kChecksumBytes = 4;
        constexpr u32 kMaxDays = 366 * 200;

        enum Field : u32
        {
            Temperature,   // 0.1 °C
            Precipitation, // 0.1 mm
            Wind,          // 0.1 m/s
            Gust,          // 0.1 m/s
            SnowDepth,     // cm
            Humidity,      // percent
            Cloud,         // percent
            WindFrom,      // eight sectors the wind comes from, clockwise from north
            FieldCount
        };

        struct Layout
        {
            u32 Offset; // bytes per day of the fields before this one
            u32 Bytes;
            i32 Missing;
            i32 Lowest;
            i32 Highest;
        };
        constexpr std::array<Layout, FieldCount> kLayout{ {
            { 0, 2, -32768, -450, 450 },
            { 2, 2, 65535, 0, 5000 },
            { 4, 2, 65535, 0, 1000 },
            { 6, 2, 65535, 0, 1000 },
            { 8, 2, 65535, 0, 1500 },
            { 10, 1, 255, 0, 100 },
            { 11, 1, 255, 0, 100 },
            { 12, 1, 255, 0, 7 },
        } };
        constexpr u32 kBytesPerDay = 13;

        u32 ReadU32(const u8* bytes)
        {
            return static_cast<u32>(bytes[0]) | static_cast<u32>(bytes[1]) << 8 | static_cast<u32>(bytes[2]) << 16 |
                   static_cast<u32>(bytes[3]) << 24;
        }

        sizet StationBytes(u32 days)
        {
            return kStationHeaderBytes + static_cast<sizet>(days) * kBytesPerDay;
        }

        std::optional<f32> Scaled(std::optional<i32> value, f32 divisor)
        {
            if (!value)
                return std::nullopt;
            return static_cast<f32>(*value) / divisor;
        }
    } // namespace

    std::optional<WeatherHistory> WeatherHistory::Parse(std::span<const u8> bytes, std::string& reason)
    {
        const auto refuse = [&reason](std::string why)
        {
            reason = std::move(why);
            return std::nullopt;
        };
        if (bytes.size() < kHeaderBytes + kChecksumBytes ||
            std::string_view(reinterpret_cast<const char*>(bytes.data()), kMagic.size()) != kMagic)
            return refuse("The file is not a weather history.");
        const u8* header = bytes.data() + kMagic.size();
        if (const u32 version = ReadU32(header); version != kVersion)
            return refuse(std::format("The weather history has version {} (expected {}). Regenerate it with tools/kestrel-climate/build_history.py.",
                                      version, kVersion));
        const u32 days = ReadU32(header + 8);
        if (days == 0 || days > kMaxDays || ReadU32(header + 12) != kStations ||
            bytes.size() != kHeaderBytes + kStations * StationBytes(days) + kChecksumBytes)
            return refuse("The size of the weather history does not match its header.");
        const sizet content = bytes.size() - kChecksumBytes;
        if (ReadU32(bytes.data() + content) != Hash::CRC32(bytes.data(), content))
            return refuse("The weather history is damaged: its checksum does not match.");

        WeatherHistory history;
        history.m_Bytes = TArray<u8>(bytes.data(), static_cast<i32>(bytes.size()));
        history.m_FirstDay = std::bit_cast<i32>(ReadU32(header + 4));
        history.m_Days = days;
        for (u32 station = 0; station < kStations; ++station)
            history.m_Altitudes[station] = std::bit_cast<f32>(ReadU32(bytes.data() + kHeaderBytes + station * StationBytes(days) + 4));
        if (!std::isfinite(history.m_Altitudes[0]) || !std::isfinite(history.m_Altitudes[1]) ||
            !(history.m_Altitudes[0] < history.m_Altitudes[1]))
            return refuse("The weather history does not list the valley station below the summit station.");
        for (const auto station : { HistoryStation::Valley, HistoryStation::Summit })
            for (u32 field = 0; field < FieldCount; ++field)
                for (u32 day = 0; day < days; ++day)
                    if (const auto value = history.Value(station, field, day);
                        value && (*value < kLayout[field].Lowest || *value > kLayout[field].Highest))
                        return refuse(std::format("The weather history holds the impossible value {} (station {}, field {}, day {}).",
                                                  *value, static_cast<u32>(station), field, day));
        return history;
    }

    std::optional<WeatherHistory> WeatherHistory::Load(const std::filesystem::path& file, std::string& reason)
    {
        Buffer bytes = FileSystem::ReadFileBinary(file);
        if (!bytes.Data)
        {
            reason = std::format("The weather history {} cannot be read.", file.string());
            return std::nullopt;
        }
        auto history = Parse({ bytes.Data, static_cast<sizet>(bytes.Size) }, reason);
        bytes.Release();
        return history;
    }

    std::optional<u32> WeatherHistory::DayIndex(const CalendarDate& date) const
    {
        const i64 day = Calendar::DaysFromCivil(date.Year, date.Month, date.Day) - m_FirstDay;
        if (day < 0 || day >= m_Days)
            return std::nullopt;
        return static_cast<u32>(day);
    }

    std::optional<i32> WeatherHistory::Value(HistoryStation station, u32 field, u32 day) const
    {
        const auto& layout = kLayout[field];
        const u8* bytes = m_Bytes.GetData() + kHeaderBytes + static_cast<sizet>(station) * StationBytes(m_Days) + kStationHeaderBytes +
                          static_cast<sizet>(layout.Offset) * m_Days + static_cast<sizet>(day) * layout.Bytes;
        i32 value = bytes[0];
        if (layout.Bytes == 2)
            value |= bytes[1] << 8;
        if (field == Temperature)
            value = static_cast<i16>(static_cast<u16>(value));
        if (value == layout.Missing)
            return std::nullopt;
        return value;
    }

    Climate::Observation WeatherHistory::MeasuredOn(const CalendarDate& date) const
    {
        Climate::Observation measured;
        const auto day = DayIndex(date);
        if (!day)
            return measured;
        const auto read = [this, index = *day](HistoryStation station, Climate::StationObservation& out)
        {
            out.TemperatureC = Scaled(Value(station, Temperature, index), 10.0f);
            out.PrecipitationMm = Scaled(Value(station, Precipitation, index), 10.0f);
            out.WindMetresPerSecond = Scaled(Value(station, Wind, index), 10.0f);
            out.GustMetresPerSecond = Scaled(Value(station, Gust, index), 10.0f);
            out.RelativeHumidity = Scaled(Value(station, Humidity, index), 100.0f);
            out.CloudFraction = Scaled(Value(station, Cloud, index), 100.0f);
        };
        read(HistoryStation::Valley, measured.Station);
        read(HistoryStation::Summit, measured.Summit);
        // The region has one wind direction and the climate takes it from the summit. The
        // station reports where the wind comes from; the simulation keeps where it goes.
        if (const auto from = Value(HistoryStation::Summit, WindFrom, *day))
            measured.WindDirection = static_cast<u8>((*from + 4) % 8);
        return measured;
    }

    std::optional<f32> WeatherHistory::SnowDepthCm(HistoryStation station, const CalendarDate& date) const
    {
        const auto day = DayIndex(date);
        return day ? Scaled(Value(station, SnowDepth, *day), 1.0f) : std::nullopt;
    }
} // namespace Kestrel::Weather
