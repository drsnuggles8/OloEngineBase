#pragma once

// The shape of a fun run and the ride down it (issue #2185): how the player's few
// points become a line, what its pieces do to a sled, how fast it gets and who tips
// over. The first kind of fun run is the toboggan run.
//
//   The player draws at most sixteen points. A point in the middle is a curve, with a
//   snow wall on its outside if the player wants one; the stretch after a point can
//   carry waves. Lay rounds the corners and cuts the line into steps of two metres,
//   which is all the ride ever reads.
//
//   A sled gains speed from the slope and loses it to the snow and the air. The rider
//   brakes with the feet, no harder than people can, for the speed they like and for
//   the curves they see coming. They misjudge a curve by a little, each in their own
//   way: who comes in faster than the curve holds tips over. So a steep piece before a
//   tight curve is dangerous because nobody can brake enough there.
//
// Whole centimetres, thousandths and milliseconds throughout: the same ride on every
// machine (G-17). Nothing here knows the scene.
//
// Every number is an EXP-05 placeholder tunable. Where they come from and the contract:
// OloEditor/KestrelProject/docs/gameplay/fun-runs.md.

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

#include <functional>
#include <span>
#include <string_view>

namespace Kestrel::FunRuns
{
    namespace Tuning
    {
        // The line's steps.
        inline constexpr i32 kStepCm = 200;
        inline constexpr i32 kMinLengthCm = 10'000;
        inline constexpr i32 kMaxLengthCm = 150'000;
        // A corner is rounded over at most this much of either side of its point.
        inline constexpr f64 kCornerMetres = 20.0;
        // A corner that turns less than this is no curve: the cosine of 8 degrees.
        inline constexpr f64 kStraightCosine = 0.990268;
        // The bed a sled rides in, and the path up beside it.
        inline constexpr f32 kBedHalfWidth = 1.75f;
        inline constexpr f32 kPathOffset = 5.0f; // clear of the foot of a wall
        // From the finish to the hut that hires out sleds, on the path's side.
        inline constexpr f32 kHutAside = 8.0f;
        // The ground a run keeps for itself, either side of the drawn line: the bed, a wall,
        // the path and what a rounded corner cuts off.
        inline constexpr f32 kCorridorHalfWidth = 10.0f;

        inline constexpr i32 kGravity = 981; // cm/s²
        // Feet on the snow for as long as it takes, cm/s². An emergency stop is 160 (KFV: 25 km/h to
        // a standstill in 15 m with winter boots), but nobody does that all the way down: so a
        // sled runs away from most people above about 15 %.
        inline constexpr i32 kBrake = 100;
        // How far ahead people see a curve and brake for it: 40 m.
        inline constexpr i32 kSeesSteps = 20;
        // Air: the share of v² lost per 100 m, thousandths (80 kg with the sled, 0.5 m²).
        inline constexpr i64 kDragPermille = 690;
        // Somebody whose sled stands pushes it along at walking pace.
        inline constexpr i32 kPushSpeed = 90;
        // The outer wall of a curve is this wide, so its height gives its slope.
        inline constexpr i32 kWallWidthCm = 200;
        // From crest to crest.
        inline constexpr i32 kWaveLengthCm = 800;
        // v² x height above which a sled leaves the crest of a wave: g L² / (2 pi²).
        inline constexpr i64 kLiftOff = 31'800'000;

        // Speeds the player sees as easy and as fast, cm/s (22 and 35 km/h). Above: too fast.
        inline constexpr i32 kEasySpeed = 610;
        inline constexpr i32 kFastSpeed = 970;
        // Who comes to the end faster than this has no room to stop, cm/s (20 km/h).
        inline constexpr i32 kFinishSpeed = 560;
        // Somewhere below the start the line may rise again by this much, no more: momentum.
        inline constexpr i32 kMaxRiseCm = 150;
        // Packed snow weighs 400 kg/m³ and a metre of wall one metre high holds one cubic metre.
        // Half the snow lying on ten metres of ground can be shovelled into it.
        inline constexpr i32 kWallCmPer100Mm = 125;
        // Below this much water in the snow, millimetres, stones show through.
        inline constexpr i32 kMinSnowMm = 25;
    } // namespace Tuning

    // A place on the laid line, absolute world centimetres, on the ground.
    struct Step
    {
        i32 X = 0;
        i32 Z = 0;
        i32 Height = 0;
        auto operator==(const Step&) const -> bool = default;
    };

    enum class PieceKind : u8
    {
        Curve,
        Waves
    };

    // Where a piece lies on the line: the steps First to Last, both included. Point is
    // the player's point it belongs to.
    struct Piece
    {
        PieceKind Kind = PieceKind::Curve;
        u8 Point = 0;
        u16 First = 0;
        u16 Last = 0;
        auto operator==(const Piece&) const -> bool = default;
    };

    // The corners rounded and cut into steps; heights are the caller's. Empty when two
    // points lie on each other or the line is longer than any run may be.
    struct Layout
    {
        OloEngine::TArray<Step> Line;
        OloEngine::TArray<Piece> Pieces;
    };
    // `waves` holds the wave height on the stretch after each point, cm; 0 for none.
    [[nodiscard]] Layout Lay(std::span<const glm::dvec2> points, std::span<const u32> waves);

    // What the snow does to a sled, thousandths of its weight.
    struct Surface
    {
        i32 Friction = 50;
        i32 Grip = 250;
        bool Bare = false;
        auto operator==(const Surface&) const -> bool = default;
    };

    // A run ready to be ridden: per step what the ride reads.
    struct Course
    {
        OloEngine::TArray<i32> Slope;  // downhill, thousandths
        OloEngine::TArray<i32> Radius; // of the curve the step lies in, cm; 0 on a straight
        OloEngine::TArray<i32> Wall;   // height on the outside there, cm
        OloEngine::TArray<i32> Wave;   // height, cm
        OloEngine::TArray<Piece> Pieces;
        i32 LengthCm = 0;
        i32 DropCm = 0;
    };
    // `size` is a piece's height as it stands now, cm.
    [[nodiscard]] Course MakeCourse(std::span<const Step> line, std::span<const Piece> pieces, const std::function<i32(i32 piece)>& size);

    // v² a sled can hold in a curve, cm²/s². A very large number on a straight.
    [[nodiscard]] i64 HoldsSquared(i32 radius, i32 wall, i32 grip);

    struct Rider
    {
        i32 Nerve = 500; // 0 a careful child to 1000: how fast they like it
        i32 Error = 0;   // thousandths by which they overrate what a curve holds
    };

    // The speed a rider likes, cm/s: 16 to 40 km/h.
    [[nodiscard]] constexpr i32 LikedSpeed(i32 nerve)
    {
        return 450 + nerve * 65 / 100;
    }

    struct Ride
    {
        u32 Milliseconds = 0;
        i32 TopSpeed = 0; // cm/s
        i32 EndSpeed = 0;
        i32 Fun = 0;       // 0 to 100
        i32 FallStep = -1; // where they tipped over
        i32 FallPiece = -1;
        u32 Flights = 0; // waves that lifted the sled
        i32 PushedCm = 0;
        [[nodiscard]] bool Fell() const
        {
            return FallStep >= 0;
        }
    };
    // `speeds` receives the speed at every step, cm/s, when given.
    [[nodiscard]] Ride RideDown(const Course& course, const Surface& surface, const Rider& rider, OloEngine::TArray<i32>* speeds = nullptr);

    // What the player is told about a place on the line, worst last.
    enum class Pace : u8
    {
        Easy,
        Fast,
        TooFast
    };
    enum class Warning : u8
    {
        None,
        TooSlow,   // people have to push
        NoRoom,    // too fast at the end to stop
        TooFast,   // faster than people like it
        TooSteep,  // steeper than its kind should be
        WavesHigh, // the sled flies too far off a wave
        Curve,     // too fast for a curve
    };
    [[nodiscard]] std::string_view Describe(Warning warning);

    struct Assessment
    {
        OloEngine::TArray<Pace> Paces; // per step
        OloEngine::TArray<i32> Speeds; // cm/s of an ordinary rider
        Warning Worst = Warning::None; // and where
        i32 WorstStep = -1;
        Ride Ordinary;
        i32 LengthCm = 0;
        i32 DropCm = 0;
        i32 SteepestPermille = 0;
        i32 Curves = 0;
        i32 Waves = 0;
        // Of ten different people, how many tip over.
        i32 FallsInTen = 0;
        // Above it, families with small children stay away.
        [[nodiscard]] bool ForFamilies() const
        {
            return Worst < Warning::TooFast && FallsInTen <= 1;
        }
    };
    [[nodiscard]] Assessment Assess(const Course& course, const Surface& surface, i32 maxSlopePermille, bool withFalls = true);

    // Why nobody can ride the line at all, or empty. `step` receives the place.
    [[nodiscard]] std::string_view Unrideable(std::span<const Step> line, i32& step);

    // On foot with a sled in tow: 4 km/h and a minute for every ten metres up.
    [[nodiscard]] u32 ClimbSeconds(i32 lengthCm, i32 riseCm);

    // The highest wall the snow there can be shovelled into, cm.
    [[nodiscard]] i32 WallFromSnow(i32 waterMm);

    [[nodiscard]] i64 SquareRoot(i64 value);
} // namespace Kestrel::FunRuns
