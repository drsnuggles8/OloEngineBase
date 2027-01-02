#pragma once

// A lift's line on the ground (#1741): the build tool's assisted tower
// engineering, the line's refusals and the 3D crossing check (AUD-23).
//
// A line runs straight from its bottom station to its top station. The
// engineering samples the ground every kProfileStep metres along it and at every
// cell crossing of the height field, then puts supports (the two stations and the
// towers between them) where the rope, hanging as a catenary under load between
// them, keeps the type's clearance over every interval between samples: each next
// support as far on as the type's spans allow (backing up from a dead end), each
// tower the lowest height that keeps the loaded rope at least
// MinRopeClearanceMetres above the ground, without the empty rope rising more
// than MaxRopeClearanceMetres above it. A chair comes in low to its stations, so
// that people board from a low deck: within its first and last MinSpanMetres,
// where no tower can stand, its rope need only keep the carriers off the ground
// (NeededClearance). C-03's optional fine-tuning: the player may pin towers at chosen points on
// the line (the engineering stands a tower there and fills the rest), and raise
// every tower by a margin, to carry the rope higher over another lift.
//
// Every refusal names its kind and says where along the line and by how much:
// the gradient (the ground for a surface lift, a span's rope for an aerial one),
// a span no tower can break (the ground too steep for a tower, or under another
// lift), the clearance (no tower height keeps it), or a crossing whose envelopes
// do not keep the vertical gap. Cost and land refusals come from the
// construction transaction. Every number is a LiftType tunable (schema 4); the
// clearances are game tuning, not engineering certification (AUD-23).
//
// All arithmetic is f64 over f32 inputs in a fixed order, and the catenary and
// swing go through the engine's PortableMath, so a quote, a command and a replay
// produce the same supports on every platform.

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Terrain/TerrainProfile.h"
#include "OloEngine/Terrain/CorridorMask.h"

#include <glm/glm.hpp>

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace OloEngine
{
    struct ContentDefinition;
}

namespace Kestrel::LiftLine
{
    // Metres between two ground samples along a line.
    inline constexpr f64 kProfileStep = 2.5;
    // A surface lift's gradient is measured over this many metres of ground.
    inline constexpr f64 kGradientBaseline = 10.0;
    // How far a pinned tower may lie off the straight station-to-station line.
    inline constexpr f64 kPinnedLateralTolerance = 0.5;
    // Tower heights come in steps of this many metres.
    inline constexpr f64 kTowerHeightStep = 0.5;
    // The most the player may raise every tower above the type's lowest.
    inline constexpr f32 kMaxClearanceMargin = 30.0f;
    // Metres a carrier keeps above the ground on its way into a low station.
    inline constexpr f64 kCarrierGap = 0.3;
    // The longest line: on the map exactly, on the ground station to station in
    // whole metres (rounded, as an operated lift registers its length).
    inline constexpr f64 kMaxLineMetres = 20'000.0;

    // A LiftType's engineering fields, as ratios and metres.
    struct Geometry
    {
        bool Aerial = false;
        f64 MaxGradient = 0.0; // rise over run
        f64 MinSpan = 0.0;
        f64 MaxSpan = 0.0;
        f64 StationRopeHeight = 0.0;
        f64 MinTowerHeight = 0.0;
        f64 MaxTowerHeight = 0.0;
        f64 MinClearance = 0.0;
        f64 MaxClearance = 0.0;
        f64 Catenary = 0.0;
        f64 CarrierDrop = 0.0;
        f64 SwingRadians = 0.0;
        f64 CrossingClearance = 0.0;
        f64 MaxTowerSlope = 0.0; // rise over run
        f64 CorridorHalfWidth = 0.0;
        i64 CostPerTower = 0; // minor units
        struct StationClear
        {
            f64 Downhill = 0.0;
            f64 Uphill = 0.0;
            f64 Left = 0.0;
            f64 Right = 0.0;
            [[nodiscard]] bool HasArea() const
            {
                return (Downhill + Uphill) > 0.0 && (Left + Right) > 0.0;
            }
        };
        StationClear BottomStation;
        StationClear TopStation;
        OloEngine::FString Name;
    };

    // The definition's geometry, or empty with the reason when a field is missing
    // or the fields contradict each other (a tower range that is empty, a span
    // range that is empty, a station rope too low or too high).
    [[nodiscard]] std::optional<Geometry> GeometryOf(const OloEngine::ContentDefinition& type, std::string* reason = nullptr);

    // How far above the ground the loaded rope must run `distance` metres along a
    // line of `horizontal` metres.
    [[nodiscard]] f64 NeededClearance(const Geometry& geometry, f64 distance, f64 horizontal);

    enum class Refusal : u8
    {
        None,
        Shape,     // the line itself: too short, a pinned tower off the line
        Land,      // off the parcel or the readable ground, no rights, over a building
        Gradient,  // too steep for the type
        Span,      // a stretch longer than the type's span with nowhere for a tower
        Clearance, // no tower height keeps the rope's clearance
        Crossing,  // another lift's envelope is too close
        Cost,      // the ledger cannot pay (the construction transaction's check)
    };

    [[nodiscard]] std::string_view RefusalName(Refusal refusal);

    // One support: a station at either end or a tower between them.
    struct Support
    {
        // Horizontal metres from the bottom station along the line.
        f64 Distance = 0.0;
        // The ground's world height under it: a tower's base, its pivot.
        f64 Ground = 0.0;
        // The rope's height above the ground there: a station's rope height or a
        // tower's height from its base to the rope.
        f64 Height = 0.0;
        bool Pinned = false;
    };

    // An engineered line.
    struct Layout
    {
        glm::dvec2 Bottom{ 0.0 };
        glm::dvec2 Top{ 0.0 };
        // Horizontal station-to-station distance, and the ground's rise.
        f64 Horizontal = 0.0;
        f64 Rise = 0.0;
        // The stations' slope distance on the ground: the lift's length.
        f64 Length = 0.0;
        // The rope's length, station to station, loaded.
        f64 RopeLength = 0.0;
        // The least loaded-rope clearance between supports, and where, once the rope
        // has left a low station (NeededClearance); the station's own height when it never does.
        // Of an engineered line only: a record does not keep it, so it is 0 in a line read back.
        f64 LeastClearance = 0.0;
        f64 LeastClearanceAt = 0.0;
        // Both stations and every tower, by distance.
        OloEngine::TArray<Support> Supports;

        [[nodiscard]] u32 TowerCount() const
        {
            return Supports.Num() >= 2 ? static_cast<u32>(Supports.Num() - 2) : 0u;
        }
        // The unit vector from the bottom station to the top, on the map.
        [[nodiscard]] glm::dvec2 Direction() const;
        [[nodiscard]] glm::dvec2 PointAt(f64 distance) const;
        // Yaw about +Y, in radians, that turns +Z onto the line's direction: the
        // heading a tower or station model faces up the line.
        [[nodiscard]] f64 Heading() const;
    };

    struct Result
    {
        Refusal Kind = Refusal::None;
        std::string Reason;
        Layout Line;

        [[nodiscard]] bool Accepted() const
        {
            return Kind == Refusal::None;
        }
    };

    // Whether a tower may not stand at a point on the map (under another lift).
    using Blocked = std::function<bool(glm::dvec2)>;

    // Adds to `distances` the horizontal distances from `from` along the line to
    // `to` where the ground's height field changes cell: between two of them the
    // ground is one bilinear patch, so the engineering's bound between samples is
    // exact (KestrelLiftLine.cpp, Interval).
    using Breaks = std::function<void(glm::dvec2 from, glm::dvec2 to, OloEngine::TArray<f64>& distances)>;

    // Engineers a line from `points` (bottom station, any pinned towers, top
    // station) with every tower at least `margin` metres above the type's lowest
    // tower. `ground` is the authoritative ground; `blocked` and `breaks` may be
    // empty (without breaks, the bound between samples is a midpoint reading,
    // not a proof).
    [[nodiscard]] Result Engineer(const Geometry& geometry, std::span<const glm::vec2> points, f64 margin,
                                  const OloEngine::TerrainProfile::HeightQuery& ground, const Blocked& blocked, const Breaks& breaks = {});

    // Whether an engineered line still keeps its type's rules on ground that changed
    // between the distances `from` and `to` along it (#2157): the rope clearances of
    // every span reaching there and a surface lift's gradient. Empty when it does,
    // otherwise the reason. The supports' own ground is the caller's to hold.
    [[nodiscard]] std::optional<std::string> CheckGround(const Layout& line, const Geometry& geometry, f64 from, f64 to,
                                                         const OloEngine::TerrainProfile::HeightQuery& ground, const Breaks& breaks);

    // The rope's height (world) at a distance along an engineered line: loaded
    // hangs as the type's catenary, empty is the straight chord between the two
    // supports (the highest the rope can be).
    [[nodiscard]] f64 RopeHeightAt(const Layout& line, const Geometry& geometry, f64 distance, bool loaded);

    // The space a line's carriers and riders occupy, for the crossing check.
    struct Envelope
    {
        f64 Bottom = 0.0;
        f64 Top = 0.0;
    };
    // At a distance along the line, with the ground there.
    [[nodiscard]] Envelope EnvelopeAt(const Layout& line, const Geometry& geometry, f64 distance, f64 ground);

    // What a line of sight meets of a lift: its stations and towers, which hide what is behind them, or the
    // rope between them, which one sees through.
    enum class Part : u8
    {
        Solid,
        Rope
    };
    // How far along the ray (world, `direction` of length 1) it meets that part before `farthest`; nothing if
    // it does not. A thin thing far away is a pixel wide, so its reach grows with the distance.
    [[nodiscard]] std::optional<f64> HitBy(const Layout& line, Part part, const glm::dvec3& origin, const glm::dvec3& direction, f64 farthest);

    // The horizontal distance from a point to the station-to-station line.
    [[nodiscard]] f64 DistanceToLine(const Layout& line, glm::dvec2 point);

    // Half the width of the band the carriers sweep, swing included.
    [[nodiscard]] f64 SweptHalfWidth(const Geometry& geometry, f64 corridorHalfWidth);

    // Clearance margin between two lifts' non-touching swept envelopes along the line.
    inline constexpr f64 kSideBySideMargin = 1.0;

    // One line as the crossing check sees it.
    struct CrossingLine
    {
        const Layout* Line = nullptr;
        const Geometry* Type = nullptr;
        f64 HalfWidth = 0.0;
    };

    // How far aside of an existing lift one of this type runs at least when both of its stations stand beside that
    // lift's own: the riders' bands and all four station yards are clear. `right` is seen from the bottom up. Zero:
    // no distance up to 60 m is enough.
    [[nodiscard]] f64 LeastSideBySide(const Geometry& type, f64 halfWidth, const CrossingLine& other, bool right);

    // The 3D clearance check between a new line and an existing lift (`other`,
    // named by `otherName` in the reason), conservative: the upper line's loaded
    // carriers against the lower line's empty rope and riders, over the whole
    // stretch where their swept bands overlap, no station or tower inside the
    // other's band, and never two surface lifts. Empty when the lines do not
    // conflict, otherwise the reason. `ground` reads the ground under the lines
    // and `breaks` gives its cell lines; a crossing with a surface lift is refused
    // without them, since its riders' ground cannot then be bounded.
    [[nodiscard]] std::optional<std::string> CheckCrossing(const CrossingLine& line, const CrossingLine& other, std::string_view otherName,
                                                           const OloEngine::TerrainProfile::HeightQuery& ground, const Breaks& breaks = {});

    // One linear section of a trail, with independent half widths at its ends.
    struct TrailSpan
    {
        OloEngine::CorridorMask::Knot From;
        OloEngine::CorridorMask::Knot To;
        enum class Join : u8
        {
            None,
            Bottom,
            Top
        };
        Join Station = Join::None;

        // A capsule or a disc (a == b) against the tapered corridor.
        [[nodiscard]] bool Overlaps(glm::dvec2 a, glm::dvec2 b, f64 radius) const;
    };

    // Upper bound on ground height in the intersection of the swept lift
    // band and the trail. No value means clearance cannot be proved.
    using BandCeiling = std::function<std::optional<f64>(glm::dvec2, glm::dvec2, f64, const TrailSpan&)>;

    // What of a lift is in a trail's way, and where: the piste tool bends the line around it.
    struct TrailConflict
    {
        enum class Kind : u8
        {
            Station,    // a station the trail does not join
            Tower,      // a tower between the trail's edges
            Track,      // a surface lift, whose riders stand on the same snow
            LowRope,    // the carriers pass too low over the skiers
            Unmeasured, // the ground or the rope here cannot be bounded
        };
        Kind What = Kind::Unmeasured;
        glm::dvec2 At{ 0.0 };
        // LowRope: metres left over the skiers, and what the type needs.
        f64 Gap = 0.0;
        f64 Needed = 0.0;
    };
    [[nodiscard]] std::optional<TrailConflict> CheckCrossing(const CrossingLine& lift, const TrailSpan& trail,
                                                             const Breaks& breaks, const BandCeiling& ceiling);
    // The conflict in the player's words, and what to do about it.
    [[nodiscard]] std::string Describe(const TrailConflict& conflict, const Geometry& type);
} // namespace Kestrel::LiftLine

namespace OloEngine
{
    template<>
    struct TIsTriviallyRelocatable<Kestrel::LiftLine::Geometry>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Kestrel::LiftLine::Geometry::Name)>;
    };

    template<>
    struct TIsTriviallyRelocatable<Kestrel::LiftLine::Layout>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Kestrel::LiftLine::Layout::Supports)>;
    };
} // namespace OloEngine
