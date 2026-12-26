#pragma once

#include "OloEngine/Atmosphere/Climate.h"

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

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
    struct CalendarDate;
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
        inline constexpr f32 kValleyFloorMetres = 836.0f;
        inline constexpr u32 kClimateYearStartMonth = 5;

        // EXP-06. Extend the local precipitation curve above the summit.
        [[nodiscard]] f32 PrecipitationScale(f32 altitudeMetres, f32 summitMetres);
        [[nodiscard]] OloEngine::Climate::SiteDay PrepareSiteDay(const OloEngine::Climate::Day& day,
                                                                 const OloEngine::Climate::RegionalNormals& normals, u32 month, f32 altitudeMetres,
                                                                 const OloEngine::Climate::Microclimate& local, glm::vec2 wind);

        [[nodiscard]] std::optional<OloEngine::Climate::RegionalNormals> ReadSliceNormals(const OloEngine::ContentDatabase& database);
        [[nodiscard]] OloEngine::Climate::DailyRolls DrawDay(KestrelRng& rng);
        // The seasonal anomalies are drawn anew on this day.
        [[nodiscard]] bool StartsClimateYear(const CalendarDate& date);
        [[nodiscard]] KestrelWeatherComponent* Find(OloEngine::Scene& scene);
        [[nodiscard]] const KestrelWeatherComponent* Find(const OloEngine::Scene& scene);

        // Consume or restore the weather for this calendar day.
        void OpenDay(OloEngine::Scene& scene, KestrelWeatherComponent& weather, const CalendarConfig& config, u64 dayStart);
        [[nodiscard]] Clock::SceneListener ClockListener();

        // The simulated wind at a place, in the direction it blows to. The one
        // place to read it: the regional wind the scene is drawn with
        // (Scene::GetWindField) is driven from the valley floor's, and its gusts
        // peak at Gust there. LiftWind takes the same sample along a lift's line (#1864).
        struct LocalWind
        {
            glm::vec2 Direction{ 1.0f, 0.0f }; // world XZ, unit length
            f32 Speed = 0.0f;                  // sustained, m/s
            f32 Gust = 0.0f;                   // the day's strongest, m/s, at least Speed
        };
        [[nodiscard]] std::optional<LocalWind> WindAt(const OloEngine::Scene& scene, glm::vec3 worldPosition);

        [[nodiscard]] std::optional<OloEngine::Climate::Conditions> Sample(const OloEngine::Scene& scene, glm::vec3 worldPosition);
        [[nodiscard]] std::optional<OloEngine::Climate::Hour> AtHour(const OloEngine::Scene& scene, glm::vec3 worldPosition, u32 hour);
        void RestorePresentation(OloEngine::Scene& scene);
        void RefreshCloudDeck(OloEngine::Scene& scene);
        void Register(OloEngine::GameModuleRegistry& registry);
    } // namespace Weather
} // namespace Kestrel
