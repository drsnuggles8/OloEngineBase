#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Snow/Snowpack.h"
#include "OloEngine/Terrain/TerrainDataOverlay.h"

#include <glm/glm.hpp>

#include <string>
#include <string_view>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::Overlays
{
    // The map overlays KESTREL draws with the engine's terrain data-overlay layer
    // (#1754). Presentation only (G-17): the module builds each one from
    // authoritative state through read-only getters, and C# hands it to the
    // engine's TerrainOverlay to draw. Nothing here changes state, and showing one
    // is not a game command. Values match Kestrel.UI.MapOverlay in C#.
    enum class Kind : u32
    {
        None = 0,
        // Terrain gradient, banded by the piste rules' maximum gradients.
        Slope = 1,
        // Each run's corridor in its assessed grade, or why it is not as advertised or invalid.
        RunDifficulty = 2,
        SnowDepth = 3,
        // What each run, and each surface lift's track, needs (Need). The mountain beside them stays uncovered.
        SnowQuality = 4,
        // How full each run is, which way guests move, and each lift's queue (GuestFlow.h, #1861).
        Guests = 5,
        Count
    };

    // What the snow of a run needs at one place, in the order of the overlay's legend.
    enum class Need : u8
    {
        Nothing,
        Grooming, // loose new snow or bumps
        Ice,
        Wet,
        Snow, // too thin to ski
        Count
    };
    // `openMm`: the packed snow a run waits for; 0 where it has enough to be open.
    [[nodiscard]] Need NeedAt(const OloEngine::Snowpack::Column& snow, i32 wear, i32 openMm);
    // The snow quality overlay at a point (absolute metres): the run or track, its snow, and why. Empty beside them.
    [[nodiscard]] std::string DescribeSnowAt(const OloEngine::Scene& scene, const glm::vec3& absolute);

    // The legend and the notes the UI shows beside an overlay: what each class
    // means, and for run difficulty one line per run with its grades and problems.
    struct Description
    {
        OloEngine::TerrainOverlayLegend Legend;
        OloEngine::TArray<OloEngine::FString> Notes;
    };

    // Describe `kind` from the world's pinned content and the piste network.
    // False, with `reason`, when the world has no content to describe it from.
    [[nodiscard]] bool Describe(const OloEngine::Scene& scene, Kind kind, Description& out, std::string& reason, u64 rating = 0);

    // The field `kind` shows, over the construction parcel's terrain, whose entity
    // UUID is `terrain`. Classes index Describe's legend.
    [[nodiscard]] bool BuildField(const OloEngine::Scene& scene, Kind kind, OloEngine::TerrainOverlayField& field, u64& terrain,
                                  std::string& reason, u64 rating = 0);

    // Changes whenever what `kind` shows may have changed: the piste network or
    // the content for run difficulty, the content for slope, the hourly
    // snowpack or new traffic for snow depth and surface quality, a class or level
    // of a run or queue for guests.
    [[nodiscard]] u64 Revision(const OloEngine::Scene& scene, Kind kind);

    // How a run's advertised grade compares with the grade it is assessed at. Only a
    // rank orders grades: two different grades of the same rank are neither easier nor
    // harder, and only the same grade is "as advertised".
    enum class GradeComparison : u8
    {
        Same,
        AdvertisedHarder,
        AdvertisedOtherGradeOfTheSameRank,
        AdvertisedEasier
    };
    [[nodiscard]] GradeComparison CompareGrades(std::string_view advertised, i64 advertisedRank, std::string_view assessed, i64 assessedRank);

    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::Overlays
