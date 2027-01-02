#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Snow/Snowpack.h"

#include <glm/glm.hpp>

#include <optional>
#include <string_view>

namespace OloEngine
{
    class CanonicalHasher;
    class GameModuleRegistry;
    class Scene;
    namespace Climate
    {
        struct Hour;
    }
} // namespace OloEngine

namespace Kestrel
{
    struct CalendarDate;
    struct KestrelWeatherComponent;
    namespace Clock
    {
        struct SceneListener;
    }
    namespace GeoReference
    {
        struct Frame;
    }
} // namespace Kestrel

namespace Kestrel::Snow
{
    inline constexpr std::string_view kChannel = "Kestrel.Snowpack";
    struct Field;
    struct Operation;

    // Indices also address the surface legend.
    enum class Quality : u8
    {
        Bare,
        Powder,
        Packed,
        Crud,
        Ice,
        Slush,
        Wet
    };

    // The guest simulation will bin passes in terrain coordinates, splitting
    // them across the travelled width. Side selects the bank for scraped snow.
    struct Traffic
    {
        i32 X;
        i32 Z;
        i32 Passes;
        i32 WidthMetres;
        i32 Side;
    };

    [[nodiscard]] const Field* Find(const OloEngine::Scene& scene);
    // Native traffic integration caches this for the duration of a guest tick.
    [[nodiscard]] Field* Find(OloEngine::Scene& scene);
    // Refrozen water at the surface that makes it ice to ski on, g/m².
    inline constexpr i32 kIceCrust = 500;
    [[nodiscard]] Quality Classify(const OloEngine::Snowpack::Column& snow, i32 wear);
    // The surface at a place, absolute metres. Packed snow without a snowpack or off
    // its terrain: a flat headless network needs neither.
    [[nodiscard]] Quality QualityAt(const OloEngine::Scene& scene, glm::vec2 absoluteXZ);
    // The snow column and the skiers' wear at a place, absolute metres; none without a snowpack or off its terrain.
    struct Surface
    {
        OloEngine::Snowpack::Column Snow;
        i32 Wear = 0;
    };
    [[nodiscard]] std::optional<Surface> SurfaceAt(const OloEngine::Scene& scene, glm::vec2 absoluteXZ);
    // How deep the snow lies at a place, absolute metres: none without a snowpack or off its terrain.
    [[nodiscard]] f32 DepthAt(const OloEngine::Scene& scene, glm::vec2 absoluteXZ);
    // The Alpine snow column. Melt follows what the two stations lost in three dry days, and settling what was
    // left of a storm on the next morning (OloEditor/KestrelProject/docs/validation/weather-history.md). More sun in exchange for even less
    // warmth fits level ground as well, and takes too much from a slope that faces the sun.
    inline constexpr OloEngine::Snowpack::Parameters kAlpine{ .ColdDensity = 270, .WetDensity = 320, .AirMeltPerDegree = 100, .OverheadMelt = 1350, .ClearSkyLoss = 215, .FreshSettlingHours = 96, .BaseSettlingHours = 480 };
    [[nodiscard]] OloEngine::Snowpack::Forcing ForcingOf(const OloEngine::Climate::Hour& hour, f32 altitudeMetres);
    // Runs the weather and the snowpack from the first of the weather component's
    // SnowFromMonth up to the world's start date, and opens the start date's weather
    // (#2169). The result is the snow, the weather and the Kestrel.Weather stream of a
    // world that started on that first and ran to the start date; no other random
    // stream is drawn from and no clock time passes. Does nothing for a world that has
    // started, already holds weather or snow, or asks for none, so a loaded save keeps
    // its own. Returns the days simulated.
    u32 SimulateAutumn(OloEngine::Scene& scene);
    void Step(Field& field, const KestrelWeatherComponent& weather, const GeoReference::Frame& geo, const CalendarDate& date, u32 hour);
    // Native simulation input. No camera, visual tracks, HUD or script writes.
    bool ApplyTraffic(Field& field, const Traffic& input);
    bool RecordTraffic(Field& field, const Traffic& input);
    bool RecordTraffic(OloEngine::Scene& scene, const Traffic& input);

    [[nodiscard]] Clock::SceneListener ClockListener();
    // Did the last shift work this run? A run too long for the shift or partly too steep
    // reports that as its result, though the crew packed the rest of it.
    [[nodiscard]] bool WasGroomed(const Operation& operation);
    void Digest(const OloEngine::Scene& scene, OloEngine::CanonicalHasher& hash);
    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::Snow
