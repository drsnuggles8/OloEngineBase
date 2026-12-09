#pragma once

#include "OloEngine/Atmosphere/Climate.h"

#include <optional>
#include <string_view>

namespace OloEngine
{
    class ContentDatabase;
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel
{
    struct CalendarConfig;
    struct KestrelRng;
    struct KestrelWeatherComponent;
    namespace Clock
    {
        struct SceneListener;
    }

    namespace Weather
    {
        inline constexpr std::string_view kChannel = "Kestrel.Weather";
        inline constexpr std::string_view kView = "Kestrel.Weather";
        inline constexpr f32 kStationElevationMetres = 766.0f;
        inline constexpr f32 kValleyFloorMetres = 836.0f;
        inline constexpr f32 kWorldOriginElevationMetres = 800.0f;

        [[nodiscard]] std::optional<OloEngine::Climate::Normals> ReadSliceNormals(const OloEngine::ContentDatabase& database);
        [[nodiscard]] OloEngine::Climate::DailyRolls DrawDay(KestrelRng& rng);
        [[nodiscard]] KestrelWeatherComponent* Find(OloEngine::Scene& scene);
        [[nodiscard]] const KestrelWeatherComponent* Find(const OloEngine::Scene& scene);

        // Consume or restore the weather for this calendar day.
        void OpenDay(OloEngine::Scene& scene, KestrelWeatherComponent& weather, const CalendarConfig& config, u64 dayStart);
        [[nodiscard]] Clock::SceneListener ClockListener();

        // Gameplay reads use world X / Z in metres and altitude above sea level.
        // For Slice Valley world Y add kWorldOriginElevationMetres.
        [[nodiscard]] std::optional<OloEngine::Climate::Conditions> Sample(const OloEngine::Scene& scene, glm::vec2 worldXZ, f32 elevationMetres);
        [[nodiscard]] glm::vec2 WorldWindDirection(u8 direction);
        void Register(OloEngine::GameModuleRegistry& registry);
    } // namespace Weather
} // namespace Kestrel
