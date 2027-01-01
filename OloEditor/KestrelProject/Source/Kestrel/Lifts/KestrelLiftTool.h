#pragma once

// The lift tool's command (#1741): one lift built in one transaction.
//
// Kestrel.BuildLift carries a lift-kind Construction::PlacementCommand (bottom
// station, any towers the player pinned, top station; the clearance margin in
// TargetHeight). Its apply places the lift-kind construction record, engineered
// and paid (KestrelLiftLine.h, the construction transaction), registers the two
// stations as lift-station nodes and the line as a directed lift segment of the
// piste network, all three bound to the record, and registers the operated lift
// on that segment (#1743). Either all of it happens or none of it: a refused
// later step takes back the earlier ones.
//
// The record then follows the construction lifecycle like any other: red until
// tested, yellow for its paid test run, green once opened; undo before first
// opening refunds it through #1850's rules, and the network elements and the
// lift follow its lifecycle (a red or missing record closes them).
//
// The C# build tool previews a line through Construction_GetLiftQuote (the
// command's own validation with a preview terrain read) and submits this
// command; it never writes state itself.

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"

#include "OloEngine/Project/GameModule/GameCommands.h"

#include <optional>
#include <string_view>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::LiftTool
{
    inline constexpr std::string_view kBuildCommand = "Kestrel.BuildLift";

    // What a built lift is made of: its record, its stations and its segment
    // (the operated lift's ID is the segment's).
    struct Built
    {
        u64 Record = 0;
        PisteNetwork::Id Bottom = 0;
        PisteNetwork::Id Top = 0;
        PisteNetwork::Id Segment = 0;
    };

    [[nodiscard]] OloEngine::GameCommandVerdict Validate(const OloEngine::Scene& scene, const Construction::PlacementCommand& command);
    [[nodiscard]] OloEngine::GameCommandVerdict Apply(OloEngine::Scene& scene, const Construction::PlacementCommand& command,
                                                      Built* built = nullptr);

    // The lift a construction record carries, if the tool built one on it: the
    // stations and segment bound to it.
    [[nodiscard]] std::optional<Built> FindBuilt(const OloEngine::Scene& scene, u64 record);

    // Where a station the player points at stands best: on the end a demolished lift left to its pistes, or beside
    // the station of a lift, so that the two run side by side.
    struct StationSnap
    {
        glm::vec2 At{ 0.0f };
        u64 Beside = 0; // the lift it runs beside, or zero for a piste's end
        // For a bottom station beside a lift: where the top station stands then.
        std::optional<glm::vec2> Top;
    };
    // `bottom` is the bottom station once it stands; the answer is then about the top one. It reads the ground,
    // and looks for the nearest place the ground allows.
    [[nodiscard]] std::optional<StationSnap> SnapStation(const OloEngine::Scene& scene, OloEngine::ContentRef type, glm::vec2 cursor,
                                                         std::optional<glm::vec2> bottom = std::nullopt);

    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::LiftTool
