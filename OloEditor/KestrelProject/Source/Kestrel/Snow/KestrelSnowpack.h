#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Snow/Snowpack.h"

#include <glm/glm.hpp>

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
    [[nodiscard]] Quality Classify(const OloEngine::Snowpack::Column& snow, i32 wear);
    // The surface at a place, absolute metres. Packed snow without a snowpack or off
    // its terrain: a flat headless network needs neither.
    [[nodiscard]] Quality QualityAt(const OloEngine::Scene& scene, glm::vec2 absoluteXZ);
    // How deep the snow lies at a place, absolute metres: none without a snowpack or off its terrain.
    [[nodiscard]] f32 DepthAt(const OloEngine::Scene& scene, glm::vec2 absoluteXZ);
    // How deep the loose snow on top of it lies, which people on foot sink into.
    [[nodiscard]] f32 LooseAt(const OloEngine::Scene& scene, glm::vec2 absoluteXZ);
    // EXP-06 Alpine response. Keep tuning on the game side of ADR 0027.
    // Wetting the surface compacts a winter column toward a proposed 320 kg/m³
    // bulk density (February sensitivity study in the snowpack contract).
    inline constexpr OloEngine::Snowpack::Parameters kAlpine{ .ColdDensity = 270, .WetDensity = 320, .AirMeltPerDegree = 120, .OverheadMelt = 1350, .ClearSkyLoss = 215 };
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
