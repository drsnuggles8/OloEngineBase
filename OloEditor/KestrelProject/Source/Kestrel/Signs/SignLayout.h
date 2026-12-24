#pragma once

// Which signs stand on the slopes, where, and what they say (#2186). Derived from the
// piste network, the lifts, the buildings and the ground on every change, itself never saved
// and never read by the simulation: the same resort always has the same signs. No
// models and no renderer here, so the rules are tested headless (PisteSignsTest).
//
// The rules (OloEditor/KestrelProject/docs/gameplay/piste-network.md#signs):
//   - a marker with the run's number on both edges of a run, every kMarkerSpacing metres;
//   - a signpost where a run starts, where runs meet or part, and at every lift station
//     a run touches. Its boards: each run that goes on from there, the nearest lift that
//     can be skied to over open runs, the nearest food and the way out;
//   - a rope across a closed run wherever it can be entered from open snow.
// A marker or post the player moved or removed (SignEdits.h) follows the player instead,
// until something is built where they put it.
// A marker or post stands on the ground, not inside a run, a lift's lane or a building.

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

#include <optional>
#include <string_view>

namespace OloEngine
{
    class Scene;
} // namespace OloEngine

namespace Kestrel::Signs
{
    // The board models there are: a run's by its difficulty, Plain for everything else.
    enum class Style : u8
    {
        Blue,
        Red,
        Black,
        Plain,
    };
    inline constexpr u32 kStyleCount = 4;
    inline constexpr u32 kRunStyleCount = 3;

    inline constexpr f64 kMarkerSpacing = 40.0; // metres along a run
    inline constexpr f64 kMarkerInset = 0.35;   // metres inside the run's edge: the forest is cleared there
    inline constexpr u32 kMaxBoards = 5;
    // A board turns away from straight ahead or straight back until this much of its
    // face shows to somebody who comes down to it.
    inline constexpr f32 kLeastFaceRadians = 0.5236f; // 30 degrees
    // Each board's own few degrees, so no two hang exactly alike.
    inline constexpr f32 kBoardJitterRadians = 0.0524f; // 3 degrees
    // One rope model's pickets stand this far apart.
    inline constexpr f64 kRopeSpan = 4.0;
    // The player may move a sign this far from where the game puts it.
    inline constexpr f64 kMoveReach = 30.0;

    // Positions are absolute world metres on the ground as it is drawn; a yaw turns a model about +Y.
    struct Marker
    {
        u64 Id = 0;     // one sign's own, the same while its run keeps its course
        u64 Object = 0; // the construction it belongs to: a later run may get this one's Id
        glm::vec3 Position{ 0.0f };
        f32 Yaw = 0.0f;
        u64 Piste = 0;
        u32 Number = 0;
        Style Colour = Style::Blue;
        OloEngine::FString Name; // the run's
    };

    struct Board
    {
        enum class Leads : u8
        {
            Run,      // Target: the named piste
            Lift,     // Target: the lift's network segment
            Building, // Target: the construction record
        };
        Leads To = Leads::Run;
        Style Colour = Style::Plain;
        u64 Target = 0;
        u32 Number = 0; // a run's; 0 for the others
        OloEngine::FString Text;
        // The unit direction (x, z) to go from here, and the board's yaw that shows it.
        glm::vec2 Heading{ 1.0f, 0.0f };
        f32 Yaw = 0.0f;
        f32 Height = 0.0f; // of its lower edge above the pole's foot
    };

    struct Signpost
    {
        u64 Id = 0; // one sign's own, as a marker's
        u64 Object = 0;
        glm::vec3 Position{ 0.0f };
        f32 Yaw = 0.0f; // of the pole
        u64 Node = 0;
        // Which way people face who come to it.
        glm::vec2 Approach{ 0.0f, 1.0f };
        OloEngine::TArray<Board> Boards; // top down
    };

    // Its two pickets stand kRopeSpan apart, each on its own ground: Position is halfway
    // between their feet, and the ground rises by Slope for each metre towards the model's +X.
    struct RopePiece
    {
        glm::vec3 Position{ 0.0f };
        f32 Yaw = 0.0f;
        f32 Slope = 0.0f;
        u64 Segment = 0;
        bool WithBoard = false; // the closure board hangs on one piece of each rope
    };

    struct Layout
    {
        OloEngine::TArray<Marker> Markers;
        OloEngine::TArray<Signpost> Posts;
        OloEngine::TArray<RopePiece> Ropes;

        // Equal for equal signs.
        [[nodiscard]] u64 Fingerprint() const;
    };

    // The signs of the scene's resort now. False when its ground cannot be read yet:
    // `out` is then empty and the caller asks again.
    [[nodiscard]] bool BuildLayout(const OloEngine::Scene& scene, Layout& out);

    // Where the game itself puts a sign, whatever the player did with it since, and the
    // construction it belongs to (0: an authored run).
    struct Home
    {
        glm::vec3 Position{ 0.0f };
        u64 Object = 0;
    };
    [[nodiscard]] std::optional<Home> HomeOf(const OloEngine::Scene& scene, u64 sign);
    // Why the player cannot take a sign away (no `to`) or put it at `to`, world metres.
    // Empty when they can.
    [[nodiscard]] std::string_view CheckEdit(const OloEngine::Scene& scene, u64 sign, std::optional<glm::dvec2> to);

    // Changes whenever something the layout is derived from may have.
    [[nodiscard]] u64 SourceKey(const OloEngine::Scene& scene);
} // namespace Kestrel::Signs

namespace OloEngine
{
    template<>
    struct TIsTriviallyRelocatable<Kestrel::Signs::Board>
    {
        using Row = Kestrel::Signs::Board;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Row::To)> && TIsTriviallyRelocatable_V<decltype(Row::Colour)> &&
                                      TIsTriviallyRelocatable_V<decltype(Row::Target)> && TIsTriviallyRelocatable_V<decltype(Row::Number)> &&
                                      TIsTriviallyRelocatable_V<decltype(Row::Text)> && TIsTriviallyRelocatable_V<decltype(Row::Heading)> &&
                                      TIsTriviallyRelocatable_V<decltype(Row::Yaw)> && TIsTriviallyRelocatable_V<decltype(Row::Height)>;
    };

    template<>
    struct TIsTriviallyRelocatable<Kestrel::Signs::Marker>
    {
        using Row = Kestrel::Signs::Marker;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Row::Id)> && TIsTriviallyRelocatable_V<decltype(Row::Object)> &&
                                      TIsTriviallyRelocatable_V<decltype(Row::Position)> && TIsTriviallyRelocatable_V<decltype(Row::Yaw)> &&
                                      TIsTriviallyRelocatable_V<decltype(Row::Piste)> && TIsTriviallyRelocatable_V<decltype(Row::Number)> &&
                                      TIsTriviallyRelocatable_V<decltype(Row::Colour)> && TIsTriviallyRelocatable_V<decltype(Row::Name)>;
    };

    template<>
    struct TIsTriviallyRelocatable<Kestrel::Signs::Signpost>
    {
        using Row = Kestrel::Signs::Signpost;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Row::Id)> && TIsTriviallyRelocatable_V<decltype(Row::Object)> &&
                                      TIsTriviallyRelocatable_V<decltype(Row::Position)> &&
                                      TIsTriviallyRelocatable_V<decltype(Row::Yaw)> && TIsTriviallyRelocatable_V<decltype(Row::Node)> && TIsTriviallyRelocatable_V<decltype(Row::Approach)> &&
                                      TIsTriviallyRelocatable_V<decltype(Row::Boards)>;
    };
} // namespace OloEngine
