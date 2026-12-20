#pragma once

#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"

namespace Kestrel
{
    struct CalendarConfig;
}

namespace Kestrel::Snow
{
    inline constexpr std::string_view kSetGrooming = "Kestrel.SetGrooming";
    inline constexpr std::string_view kOperationsView = "Kestrel.SnowOperations";

    struct GroomingCommand
    {
        u64 Id;
        Priority Order;
        u32 Reserved = 0;
    };
    static_assert(sizeof(GroomingCommand) == 16);

    [[nodiscard]] i32 OutputPermille(f32 wetBulbC);
    void Groom(OloEngine::Scene& scene, Field& field, const CalendarConfig& config, u64 close);
    void OperateHour(OloEngine::Scene& scene, Field& field, const KestrelWeatherComponent& weather,
                     const GeoReference::Frame& geo, const CalendarDate& date, u32 hour);
    void RegisterOperations(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::Snow
