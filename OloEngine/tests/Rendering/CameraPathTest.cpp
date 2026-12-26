// OLO_TEST_LAYER: unit

// The camera paths a picture mode and the play-and-film check share (CameraPath.h, #2183): a
// flight passes its points, keeps one speed, has no corner, and stays above the ground.

#include "OloEnginePCH.h"

#include "OloEngine/Renderer/Camera/CameraPath.h"
#include "OloEngine/Renderer/Camera/EditorCamera.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        namespace CP = CameraPath;

        CP::Point At(const glm::vec3& position, const f32 yaw = 0.0f, const f32 fov = 45.0f)
        {
            CP::Point point;
            point.At = { position, yaw };
            point.FovDegrees = fov;
            return point;
        }

        // Places a player would choose: far apart, close together, and a sharp turn.
        std::vector<CP::Point> SomeFlight()
        {
            return { At({ 0, 100, 0 }, 350.0f), At({ 400, 160, -50 }, 10.0f), At({ 430, 165, -60 }, 40.0f), At({ 100, 300, -700 }, 200.0f, 20.0f) };
        }
    } // namespace

    TEST(CameraPath, OrientationLooksWhereTheAnglesSayAndRollLowersTheRightSide)
    {
        for (const CP::Pose pose : { CP::Pose{ {}, 0, 0 }, CP::Pose{ {}, 130, 35 }, CP::Pose{ {}, -70, -60 } })
        {
            const glm::vec3 forward = CP::Orientation(pose) * glm::vec3(0, 0, -1);
            EXPECT_LT(glm::distance(forward, CP::Forward(pose.YawDegrees, pose.PitchDegrees)), 1.0e-5f);
            EditorCamera camera(45.0f, 1.0f, 0.1f, 100.0f);
            camera.SetPose({}, glm::radians(pose.YawDegrees), glm::radians(pose.PitchDegrees));
            EXPECT_LT(glm::distance(forward, camera.GetForwardDirection()), 1.0e-4f) << "the editor camera's angles";
        }
        const glm::vec3 right = CP::Orientation({ {}, 0, 0, 20.0f }) * glm::vec3(1, 0, 0);
        EXPECT_LT(right.y, -0.3f);
    }

    TEST(CameraPath, AFlightStartsAndEndsAtItsPointsAndPassesTheOthers)
    {
        const auto points = SomeFlight();
        const CP::Flight flight(points);
        ASSERT_FALSE(flight.IsEmpty());
        EXPECT_LT(glm::distance(flight.At(0.0f).At.Position, points.front().At.Position), 1.0e-2f);
        EXPECT_LT(glm::distance(flight.At(1.0f).At.Position, points.back().At.Position), 1.0e-2f);
        EXPECT_NEAR(flight.At(1.0f).FovDegrees, 20.0f, 1.0e-3f);
        for (const auto& point : points)
        {
            f32 nearest = std::numeric_limits<f32>::max();
            for (i32 i = 0; i <= 20'000; ++i)
                nearest = std::min(nearest, glm::distance(flight.At(static_cast<f32>(i) / 20'000.0f).At.Position, point.At.Position));
            EXPECT_LT(nearest, 0.2f);
        }
    }

    TEST(CameraPath, AFlightHasOneSpeedBetweenItsSoftStartAndStopAndNoCorner)
    {
        const CP::Flight flight(SomeFlight());
        constexpr i32 kSteps = 2'000;
        std::vector<glm::vec3> positions;
        for (i32 i = 0; i <= kSteps; ++i)
            positions.push_back(flight.At(static_cast<f32>(i) / kSteps).At.Position);

        const f32 cruise = flight.Length() / (1.0f - CP::Flight::kEase) / kSteps;
        f32 sharpest = 1.0f;
        for (i32 i = 1; i < kSteps; ++i)
        {
            const glm::vec3 in = positions[i] - positions[i - 1];
            const glm::vec3 out = positions[i + 1] - positions[i];
            const f32 t = static_cast<f32>(i) / kSteps;
            if (t > CP::Flight::kEase && t < 1.0f - CP::Flight::kEase)
                EXPECT_NEAR(glm::length(out), cruise, 0.03f * cruise) << "at " << t;
            EXPECT_LE(glm::length(out), 1.03f * cruise);
            if (glm::length(in) > 1.0e-3f && glm::length(out) > 1.0e-3f)
                sharpest = std::min(sharpest, glm::dot(glm::normalize(in), glm::normalize(out)));
        }
        EXPECT_GT(sharpest, std::cos(glm::radians(20.0f))) << "the direction never jumps (a corner here turns by more than 90 degrees)";
        EXPECT_LT(glm::distance(positions[0], positions[1]), 0.02f * cruise) << "it starts from standing still";
        EXPECT_LT(glm::distance(positions[kSteps - 1], positions[kSteps]), 0.02f * cruise) << "and stops the same way";
    }

    TEST(CameraPath, EaseIsMonotoneAndReachesBothEnds)
    {
        EXPECT_NEAR(CP::Flight::Ease(0.0f), 0.0f, 1.0e-6f);
        EXPECT_NEAR(CP::Flight::Ease(0.5f), 0.5f, 1.0e-6f);
        EXPECT_NEAR(CP::Flight::Ease(1.0f), 1.0f, 1.0e-6f);
        for (i32 i = 0; i < 1'000; ++i)
            EXPECT_GE(CP::Flight::Ease(static_cast<f32>(i + 1) / 1'000.0f), CP::Flight::Ease(static_cast<f32>(i) / 1'000.0f));
    }

    TEST(CameraPath, AnglesGoTheShortWayAndNothingOvershootsItsNeighbours)
    {
        const CP::Flight flight(std::array{ At({ 0, 0, 0 }, 350.0f, 45.0f), At({ 100, 0, 0 }, 10.0f, 45.0f), At({ 200, 0, 0 }, 30.0f, 60.0f) });
        for (i32 i = 0; i <= 100; ++i)
        {
            const auto now = flight.At(static_cast<f32>(i) / 100.0f);
            const f32 yaw = std::remainder(now.At.YawDegrees, 360.0f);
            EXPECT_GE(yaw, -10.01f);
            EXPECT_LE(yaw, 30.01f);
            EXPECT_GE(now.FovDegrees, 44.99f) << "a lens that does not change between two points stays";
            EXPECT_LE(now.FovDegrees, 60.01f);
        }
    }

    TEST(CameraPath, AFlightIsLiftedOverTheGroundWithoutAJump)
    {
        // A sharp ridge right across a level flight.
        const auto ridge = [](const f32 x, f32) -> std::optional<f32>
        { return std::max(0.0f, 80.0f - 4.0f * std::abs(x - 500.0f)); };
        const std::array points{ At({ 0, 10, 0 }), At({ 1000, 10, 0 }) };
        const CP::Flight flight(points, ridge, 2.0f);
        f32 before = flight.At(0.0f).At.Position.y;
        f32 highest = before;
        for (i32 i = 1; i <= 2'000; ++i)
        {
            const glm::vec3 at = flight.At(static_cast<f32>(i) / 2'000.0f).At.Position;
            EXPECT_GE(at.y, *ridge(at.x, at.z) + 2.0f - 0.1f) << "x " << at.x;
            EXPECT_LT(std::abs(at.y - before), 1.0f) << "the camera rises smoothly";
            before = at.y;
            highest = std::max(highest, at.y);
        }
        EXPECT_GT(highest, 80.0f);
        EXPECT_NEAR(flight.At(0.0f).At.Position.y, 10.0f, 1.0e-3f) << "far from the ridge nothing changes";
        // The control: without the ground the same flight goes through the ridge.
        EXPECT_NEAR(CP::Flight(points).At(0.5f).At.Position.y, 10.0f, 1.0e-3f);
    }

    TEST(CameraPath, AFlightKeepsItsSpeedWhileItClimbsOverARidge)
    {
        const auto ridge = [](const f32 x, f32) -> std::optional<f32>
        { return std::max(0.0f, 80.0f - 4.0f * std::abs(x - 150.0f)); };
        const CP::Flight flight(std::array{ At({ 0, 10, 0 }), At({ 300, 10, 0 }) }, ridge, 2.0f);
        constexpr i32 kSteps = 2'000;
        const f32 cruise = flight.Length() / (1.0f - CP::Flight::kEase) / kSteps;
        f32 steepest = 0.0f;
        glm::vec3 last = flight.At(CP::Flight::kEase).At.Position;
        for (i32 i = static_cast<i32>(CP::Flight::kEase * kSteps) + 1; i < static_cast<i32>((1.0f - CP::Flight::kEase) * kSteps); ++i)
        {
            const glm::vec3 at = flight.At(static_cast<f32>(i) / kSteps).At.Position;
            EXPECT_NEAR(glm::distance(last, at), cruise, 0.03f * cruise) << "x " << at.x;
            steepest = std::max(steepest, std::abs(at.y - last.y) / std::max(at.x - last.x, 1.0e-3f));
            last = at;
        }
        EXPECT_GT(steepest, 0.8f) << "the control: it climbs steeply enough to be faster by a quarter";
        EXPECT_GT(flight.Length(), 330.0f) << "the climb is part of the way";
    }

    TEST(CameraPath, AFlightMissesNoRidgeBetweenItsMeasurements)
    {
        // Two metres wide, and between two of the path's own samples.
        constexpr f32 kRidge = 501.953125f;
        const auto ridge = [](const f32 x, f32) -> std::optional<f32>
        { return std::max(0.0f, 3.0f - 3.0f * std::abs(x - kRidge)); };
        const auto lines = [](const glm::dvec2 from, const glm::dvec2 to, TArray<f64>& metres)
        {
            for (const f64 x : { kRidge - 1.0, static_cast<f64>(kRidge), kRidge + 1.0 })
            {
                if (x > from.x && x < to.x)
                    metres.Add(x - from.x);
            }
        };
        const auto lowest = [&ridge](const CP::Flight& flight)
        {
            f32 over = std::numeric_limits<f32>::max();
            for (i32 i = 0; i <= 100'000; ++i)
            {
                const glm::vec3 at = flight.At(static_cast<f32>(i) / 100'000.0f).At.Position;
                over = std::min(over, at.y - *ridge(at.x, at.z));
            }
            return over;
        };
        const std::array points{ At({ 0, 2, 0 }), At({ 1000, 2, 0 }) };
        EXPECT_LT(lowest(CP::Flight(points)), -0.9f) << "the control: the plain flight goes through it";
        EXPECT_GE(lowest(CP::Flight(points, ridge, 2.0f, lines)), 1.99f);
        EXPECT_GE(lowest(CP::Flight(points, ridge, 2.0f)), 1.0f) << "ground without known cells: within what half a metre hides";
    }

    TEST(CameraPath, ALookFindsTheFirstGroundOnItsWay)
    {
        // A ridge nearer than half the height over the ground before it.
        const auto ridge = [](const f32 x, f32) -> std::optional<f32>
        { return x > 500.0f ? std::nullopt : std::optional(std::max(0.0f, 120.0f - 12.0f * std::abs(x - 25.0f))); };
        const auto lines = [](const glm::dvec2, const glm::dvec2, TArray<f64>& metres)
        {
            // In no order, as a grid's two directions come.
            for (const f64 x : { 500.0, 35.0, 15.0, 25.0 })
                metres.Add(x);
        };
        const auto look = [&](const glm::vec3& from, const glm::vec3& to, const CP::GroundLines& cells)
        { return CP::FirstGroundOn(from, to, ridge, cells); };
        for (const CP::GroundLines& cells : { CP::GroundLines(lines), CP::GroundLines() })
        {
            const auto share = look({ 0, 100, 0 }, { 1000, 100, 0 }, cells);
            ASSERT_TRUE(share);
            EXPECT_NEAR(*share * 1000.0f, 15.0f + 10.0f * 100.0f / 120.0f, 0.05f);
            EXPECT_FALSE(look({ 0, 130, 0 }, { 1000, 130, 0 }, cells)) << "over the ridge and off the ground";
            const auto down = look({ 25, 200, 0 }, { 25, 0, 0 }, cells);
            ASSERT_TRUE(down);
            EXPECT_NEAR(*down, 0.4f, 1.0e-4f) << "straight down";
        }

        // Inside one cell the ground bends: height 8 u v along its diagonal.
        const auto saddle = [](const f32 x, const f32 z) -> std::optional<f32>
        { return 0.08f * x * z; };
        const auto one = [](const glm::dvec2, const glm::dvec2, TArray<f64>&) {};
        const auto bend = CP::FirstGroundOn({ 0, 2, 0 }, { 10, 2, 10 }, saddle, one);
        ASSERT_TRUE(bend);
        EXPECT_NEAR(*bend, 0.5f, 1.0e-4f);
        const auto hump = CP::HighestOver({ 0, 0, 10 }, { 10, 0, 0 }, saddle, one);
        ASSERT_TRUE(hump);
        EXPECT_NEAR(*hump, 2.0f, 1.0e-4f) << "the top lies between the ends, which are at 0";
    }

    TEST(CameraPath, AnglesTurnAsFastAfterAPointAsBeforeIt)
    {
        // A long span, a short one and a long one, each with the same turn.
        const CP::Flight flight(std::array{ At({ 0, 0, 0 }, 0.0f), At({ 100, 0, 0 }, 30.0f), At({ 110, 0, 0 }, 60.0f), At({ 210, 0, 0 }, 90.0f) });
        std::vector<glm::vec2> passed; // x and yaw
        for (i32 i = 0; i <= 40'000; ++i)
        {
            const auto now = flight.At(static_cast<f32>(i) / 40'000.0f).At;
            passed.emplace_back(now.Position.x, now.YawDegrees);
        }
        for (const f32 point : { 100.0f, 110.0f })
        {
            const auto at = std::ranges::lower_bound(passed, point, {}, [](const glm::vec2& p)
                                                     { return p.x; });
            const auto perMetre = [](const glm::vec2& from, const glm::vec2& to)
            { return (to.y - from.y) / (to.x - from.x); };
            const f32 before = perMetre(*(at - 10), *at);
            const f32 after = perMetre(*at, *(at + 10));
            EXPECT_GT(before, 0.1f);
            EXPECT_NEAR(after / before, 1.0f, 0.25f) << "at " << point << ": ten times as fast when it goes by the points' numbers";
        }
    }

    TEST(CameraPath, AFlightDoesNotSwingOutOverTheEdgeOfTheGround)
    {
        const auto map = [](const f32 x, f32) -> std::optional<f32>
        { return x > 1000.0f ? std::nullopt : std::optional(0.0f); };
        const auto widest = [](const CP::Flight& flight)
        {
            f32 x = 0.0f;
            for (i32 i = 0; i <= 2'000; ++i)
                x = std::max(x, flight.At(static_cast<f32>(i) / 2'000.0f).At.Position.x);
            return x;
        };
        // Near the edge the curve is drawn in and stays a curve; along it, it is straight.
        for (const f32 edge : { 990.0f, 1000.0f })
        {
            const std::array points{ At({ 900, 50, 0 }), At({ edge, 50, 0 }), At({ edge, 50, 100 }), At({ 900, 50, 100 }) };
            EXPECT_GT(widest(CP::Flight(points)), 1'001.0f) << "the control: the plain curve leaves the ground";
            const CP::Flight flight(points, map, 2.0f);
            EXPECT_LE(widest(flight), 1'000.001f);
            EXPECT_LT(glm::distance(flight.At(1.0f).At.Position, points.back().At.Position), 1.0e-2f);
            f32 sharpest = 1.0f;
            for (i32 i = 2; i <= 500; ++i)
            {
                const auto at = [&flight](const i32 step)
                { return flight.At(static_cast<f32>(step) / 500.0f).At.Position; };
                const glm::vec3 in = at(i - 1) - at(i - 2);
                const glm::vec3 out = at(i) - at(i - 1);
                if (glm::length(in) > 1.0e-3f && glm::length(out) > 1.0e-3f)
                    sharpest = std::min(sharpest, glm::dot(glm::normalize(in), glm::normalize(out)));
            }
            if (edge < 1000.0f)
                EXPECT_GT(sharpest, std::cos(glm::radians(20.0f))) << "no corner";
        }
        // Places beyond the ground are flown to as planned.
        const std::array beyond{ At({ 900, 50, 0 }), At({ 1'100, 50, 0 }), At({ 1'100, 50, 100 }), At({ 900, 50, 100 }) };
        EXPECT_NEAR(widest(CP::Flight(beyond, map, 2.0f)), widest(CP::Flight(beyond)), 1.0e-3f);
    }

    TEST(CameraPath, ATurnOnTheSpotTakesTimeAndUnusablePointsMakeNoFlight)
    {
        const CP::Flight turn(std::array{ At({ 5, 5, 5 }, 0.0f), At({ 5, 5, 5 }, 90.0f) });
        ASSERT_FALSE(turn.IsEmpty());
        EXPECT_NEAR(turn.Length(), CP::Flight::kTurnMetres, 1.0e-3f);
        EXPECT_NEAR(turn.At(0.5f).At.YawDegrees, 45.0f, 1.0f);
        EXPECT_LT(glm::distance(turn.At(0.5f).At.Position, glm::vec3(5.0f)), 1.0e-4f);

        EXPECT_TRUE(CP::Flight().IsEmpty());
        EXPECT_TRUE(CP::Flight(std::array{ At({ 1, 2, 3 }) }).IsEmpty());
        EXPECT_TRUE(CP::Flight(std::array{ At({ 1, 2, 3 }), At({ std::numeric_limits<f32>::quiet_NaN(), 0, 0 }) }).IsEmpty());
    }

    TEST(CameraPath, TheCircleGoesThroughWhereItsBearingWasTaken)
    {
        const glm::vec3 centre{ 30, 600, -40 };
        const glm::vec3 from{ 80, 640, 20 };
        const f32 radius = glm::distance(glm::vec2(from.x, from.z), glm::vec2(centre.x, centre.z));
        const auto pose = CP::OnCircle(centre, radius, 40.0f, CP::BearingFrom(centre, from));
        EXPECT_LT(glm::distance(pose.Position, from), 1.0e-2f);
        EXPECT_LT(glm::distance(CP::Forward(pose.YawDegrees, pose.PitchDegrees), glm::normalize(centre - from)), 1.0e-4f);
    }
} // namespace OloEngine::Tests
