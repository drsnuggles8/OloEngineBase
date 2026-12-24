#pragma once

// Bends a drawn piste into one that can be built (#2206).
//
// The player says where the piste goes: a station, a few places down the mountain, a station. The game
// adds the short curve away from a station and back to one, leads the line beside a lift instead of under it,
// round a tower or a building, narrows it where it meets a station and turns a line round that
// was drawn uphill. It refuses only what no such bend repairs, with the place and one short text.
//
// Nothing here loosens a rule: every try goes through the same checks as the command
// (TrailDraft::Lay), the distance to a lift included, and the first try that passes them wins. The
// command checks the result once more. Reads only; the distances are EXP-05 proposals.

#include "Kestrel/Construction/KestrelTrailLine.h"
#include "Kestrel/Network/KestrelTrailTool.h"

#include "OloEngine/Core/Base.h"

#include <array>

namespace OloEngine
{
    class Scene;
}

namespace Kestrel::PisteNetwork
{
    struct TrailFit
    {
        // What to build: the bent line with its price, ready to send when Quote is accepted. When it is
        // not, the last try, to show where it fails.
        TrailCommand Sketch;
        TrailQuote Quote;
        Construction::TrailLine Line; // Sketch's
        // For each drawn point its index in Sketch, or -1 where a bend took its place.
        std::array<i32, Construction::kMaxShapePoints> PointOf{};
        // The line runs from the last drawn point to the first, because that is the way down.
        bool Reversed = false;
    };

    // `drawn` is what the player clicked, with kSmoothTrail and kChooseRating as wanted. Its first and
    // last point may join a node.
    [[nodiscard]] TrailFit FitTrail(const OloEngine::Scene& scene, const TrailCommand& drawn);
} // namespace Kestrel::PisteNetwork
