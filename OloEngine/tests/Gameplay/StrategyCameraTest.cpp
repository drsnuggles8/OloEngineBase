// OLO_TEST_LAYER: unit
//
// Guards the strategy camera's rules (issue #2205) without a scene, a window or physics:
// StrategyCameraRig over ground given by a formula, and StrategyCameraControls over samples of the
// player's hands. The same rig over KESTREL's real mountain and through a scene's frame is
// Functional/Gameplay/StrategyCameraRigTest.cpp.

#include "OloEngine/Gameplay/Strategy/StrategyCameraControls.h"
#include "OloEngine/Gameplay/Strategy/StrategyCameraRig.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>
#include <optional>
#include <random>
#include <span>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr StrategyCameraSettings kMap{ { -4990.0f, -4990.0f }, { 4990.0f, 4990.0f } };
        // The strictest screen the game is played on.
        constexpr f64 kScreenHeight = 2160.0;

        [[nodiscard]] f64 Flat(f64, f64)
        {
            return 100.0;
        }

        // Hills of 400 m with ridges on them, and bumps of 1.5 m every few metres.
        [[nodiscard]] f64 Rough(const f64 x, const f64 z)
        {
            return 600.0 + 400.0 * std::sin(x / 900.0) * std::cos(z / 1100.0) + 60.0 * std::sin(x / 130.0 + 1.0) * std::sin(z / 170.0) +
                   1.5 * std::sin(x / 7.0) * std::cos(z / 6.0);
        }

        using Height = f64 (*)(f64, f64);

        [[nodiscard]] StrategyCameraWorld WorldOf(const Height height, const std::span<const StrategyCameraObstacle> obstacles = {})
        {
            StrategyCameraWorld world;
            world.Ground = [height](const glm::vec2 xz, const f32 radius) -> std::optional<f32>
            {
                // A sphere rests on the highest ground under it.
                f64 top = height(xz.x, xz.y);
                if (radius > 0.0f)
                {
                    for (const f64 x : { -1.0, 0.0, 1.0 })
                    {
                        for (const f64 z : { -1.0, 0.0, 1.0 })
                            top = std::max(top, height(xz.x + x * radius, xz.y + z * radius));
                    }
                }
                return static_cast<f32>(top + radius);
            };
            world.Ray = [height](const glm::vec3 origin, const glm::vec3 direction) -> std::optional<f32>
            {
                const auto above = [&](const f64 t)
                {
                    const glm::dvec3 p = glm::dvec3(origin) + glm::dvec3(direction) * t;
                    return p.y - height(p.x, p.z);
                };
                f64 last = above(0.0);
                if (last < 0.0)
                    return std::nullopt;
                for (f64 t = 0.0; t < 40'000.0;)
                {
                    const f64 from = t;
                    t += std::max(0.5, 0.02 * last + 0.004 * t);
                    last = above(t);
                    if (last >= 0.0)
                        continue;
                    f64 low = from;
                    f64 high = t;
                    for (u32 i = 0; i < 50; ++i)
                    {
                        const f64 middle = 0.5 * (low + high);
                        (above(middle) < 0.0 ? high : low) = middle;
                    }
                    return static_cast<f32>(0.5 * (low + high));
                }
                return std::nullopt;
            };
            world.Obstacles = obstacles;
            return world;
        }

        [[nodiscard]] StrategyCameraRig RigAt(const Height height, const f32 distance, const f32 pitch = 1.0f, const glm::vec2 at = { 120.0f, -300.0f })
        {
            StrategyCameraRig rig;
            rig.LookFrom(kMap, { at.x, static_cast<f32>(height(at.x, at.y)), at.y }, 0.4f, pitch, distance);
            return rig;
        }

        // How far, in pixels of a 4K screen, a point has moved from where it was asked to be.
        [[nodiscard]] f64 PixelsOff(const StrategyCameraRig& rig, const glm::dvec3& point, const glm::vec2 wanted)
        {
            const StrategyCameraLens lens;
            const glm::dvec2 off = StrategyCameraRig::Project(rig.GetPose(), lens, point) - glm::dvec2(wanted);
            return glm::length(off * glm::dvec2(kScreenHeight * lens.Aspect, kScreenHeight));
        }

        [[nodiscard]] f64 Degrees(const f32 radians)
        {
            return glm::degrees(static_cast<f64>(radians));
        }

        constexpr std::array<glm::vec2, 3> kPointers{ { { 0.5f, 0.5f }, { 0.2f, 0.7f }, { 0.8f, 0.35f } } };
        constexpr std::array<f32, 3> kDistances{ 60.0f, 500.0f, 3'000.0f };
    } // namespace

    // #2205's acceptance: within 2 pixels while turning, zooming and pulling the ground.
    TEST(StrategyCameraRig, ThePlaceUnderThePointerStaysThereWhileTurningZoomingAndPulling)
    {
        f64 worstTurn = 0.0;
        f64 worstZoom = 0.0;
        f64 worstPull = 0.0;
        for (const Height height : { &Flat, &Rough })
        {
            const auto world = WorldOf(height);
            for (const f32 distance : kDistances)
            {
                for (const glm::vec2 pointer : kPointers)
                {
                    auto turning = RigAt(height, distance);
                    (void)turning.Step(1.0f / 60.0f, { .Pointer = pointer, .Gesture = StrategyCameraGesture::Turn }, {}, world);
                    ASSERT_TRUE(turning.GetAnchor());
                    const glm::dvec3 held = *turning.GetAnchor();
                    const auto before = turning.GetPose();
                    f32 turned = 0.0f; // the hand swings back again
                    for (u32 i = 0; i < 120; ++i)
                    {
                        const f32 t = static_cast<f32>(i);
                        (void)turning.Step(1.0f / 60.0f,
                                           { .Pointer = pointer, .Gesture = StrategyCameraGesture::Turn, .Turn = { 0.02f * std::cos(t / 40.0f), 0.012f * std::sin(t / 14.0f) } },
                                           {}, world);
                        worstTurn = std::max(worstTurn, PixelsOff(turning, held, pointer));
                        turned = std::max(turned, std::abs(turning.GetPose().Rotation.y - before.Rotation.y));
                    }
                    EXPECT_GT(turned, 0.3f) << "the view did turn";

                    // The ground really under the pointer, not what the rig says it holds.
                    auto zooming = RigAt(height, distance);
                    const glm::dvec3 eye = zooming.GetPose().Position;
                    const glm::quat view(zooming.GetPose().Rotation);
                    const StrategyCameraLens lens;
                    const glm::vec3 ray = view * glm::normalize(glm::vec3((2.0f * pointer.x - 1.0f) * lens.TanHalfFov * lens.Aspect,
                                                                          (1.0f - 2.0f * pointer.y) * lens.TanHalfFov, -1.0f));
                    const auto hit = world.Ray(glm::vec3(eye), ray);
                    ASSERT_TRUE(hit);
                    ASSERT_LT(*hit, StrategyCameraRig::kFarthestAnchor * distance);
                    const glm::dvec3 ground = eye + glm::dvec3(ray) * static_cast<f64>(*hit);
                    for (u32 i = 0; i < 100; ++i)
                    {
                        const f32 wheel = i % 6 == 0 ? (i < 60 ? -0.22f : 0.22f) : 0.0f;
                        (void)zooming.Step(1.0f / 60.0f, { .Pointer = pointer, .WheelZoom = wheel }, {}, world);
                        worstZoom = std::max(worstZoom, PixelsOff(zooming, ground, pointer));
                    }

                    auto pulling = RigAt(height, distance);
                    glm::vec2 hand = pointer;
                    (void)pulling.Step(1.0f / 60.0f, { .Pointer = hand, .Gesture = StrategyCameraGesture::Grab }, {}, world);
                    ASSERT_TRUE(pulling.GetAnchor());
                    const glm::dvec3 grabbed = *pulling.GetAnchor();
                    for (u32 i = 0; i < 90; ++i)
                    {
                        const f32 t = static_cast<f32>(i);
                        hand += glm::vec2(0.004f * std::cos(t / 20.0f), 0.003f * std::sin(t / 11.0f));
                        (void)pulling.Step(1.0f / 60.0f, { .Pointer = hand, .Gesture = StrategyCameraGesture::Grab }, {}, world);
                        worstPull = std::max(worstPull, PixelsOff(pulling, grabbed, hand));
                    }
                }
            }
        }
        EXPECT_LT(worstTurn, 2.0);
        EXPECT_LT(worstZoom, 2.0);
        EXPECT_LT(worstPull, 2.0);
        RecordProperty("worst_pixels_turning", std::to_string(worstTurn));
        RecordProperty("worst_pixels_zooming", std::to_string(worstZoom));
        RecordProperty("worst_pixels_pulling", std::to_string(worstPull));
    }

    // #2205's acceptance: the same path at 30, 60 and 144 frames a second.
    TEST(StrategyCameraRig, ThePathIsTheSameAtEveryFrameRate)
    {
        const auto world = WorldOf(&Rough);
        enum class Hand
        {
            Pan,
            Turn,
            Wheel,
            Keys
        };
        struct Moment
        {
            StrategyCameraPose Pose;
            f32 Distance;
        };
        const auto run = [&world](const u32 rate, const Hand hand)
        {
            auto rig = RigAt(&Rough, 400.0f);
            const f32 dt = 1.0f / static_cast<f32>(rate);
            std::vector<Moment> moments;
            // Frames from 0 s: something held for the first second, then two halves to settle.
            for (u32 frame = 0; frame < 2 * rate; ++frame)
            {
                const bool held = frame < rate;
                StrategyCameraIntent intent{ .Pointer = { 0.6f, 0.4f } };
                switch (hand)
                {
                    case Hand::Pan:
                        intent.PanRate = held ? glm::vec2(0.3f, 1.0f) : glm::vec2(0.0f);
                        break;
                    case Hand::Turn:
                        intent.Gesture = held ? StrategyCameraGesture::Turn : StrategyCameraGesture::None;
                        intent.Turn = held ? glm::vec2(1.2f, 0.3f) * dt : glm::vec2(0.0f);
                        break;
                    case Hand::Wheel:
                        intent.WheelZoom = frame % (rate / 2) == 0 && frame <= rate ? -0.22f : 0.0f;
                        break;
                    case Hand::Keys:
                        intent.TurnRate = held ? 1.0f : 0.0f;
                        intent.ZoomRate = frame < rate / 2 ? -1.0f : 0.0f;
                        break;
                }
                (void)rig.Step(dt, intent, {}, world);
                if ((frame + 1) % (rate / 2) == 0)
                    moments.push_back({ rig.GetPose(), rig.GetDistance() });
            }
            return moments;
        };
        for (const Hand hand : { Hand::Pan, Hand::Turn, Hand::Wheel, Hand::Keys })
        {
            const auto fast = run(144, hand);
            ASSERT_EQ(fast.size(), 4u);
            EXPECT_GT(glm::length(fast[1].Pose.Position - RigAt(&Rough, 400.0f).GetPose().Position), 10.0f) << "the camera did move";
            for (const u32 rate : { 30u, 60u })
            {
                const auto slow = run(rate, hand);
                ASSERT_EQ(slow.size(), fast.size());
                for (sizet i = 0; i < fast.size(); ++i)
                {
                    // 0.1 m from 400 m away is less than a pixel at 4K.
                    EXPECT_LT(glm::length(slow[i].Pose.Position - fast[i].Pose.Position), 0.1f) << rate << " fps, hand " << static_cast<int>(hand) << ", " << i;
                    EXPECT_LT(glm::length(slow[i].Pose.Rotation - fast[i].Pose.Rotation), 0.0002f) << rate << " fps, hand " << static_cast<int>(hand) << ", " << i;
                    EXPECT_NEAR(slow[i].Distance / fast[i].Distance, 1.0f, 0.01f) << rate << " fps, hand " << static_cast<int>(hand) << ", " << i;
                }
            }
        }
    }

    TEST(StrategyCameraRig, AnswersInTheFirstFrameAndSettlesWithoutOvershooting)
    {
        const auto world = WorldOf(&Flat);
        constexpr f32 dt = 1.0f / 144.0f;
        const auto start = RigAt(&Flat, 500.0f).GetPose();

        auto turned = RigAt(&Flat, 500.0f);
        (void)turned.Step(dt, { .Gesture = StrategyCameraGesture::Turn, .Turn = { 0.1f, 0.0f } }, {}, world);
        EXPECT_LT(turned.GetPose().Rotation.y, start.Rotation.y) << "to the right, in the same frame";
        f32 last = turned.GetPose().Rotation.y;
        for (u32 i = 0; i < 36; ++i) // a quarter of a second
        {
            (void)turned.Step(dt, {}, {}, world);
            EXPECT_LE(turned.GetPose().Rotation.y, last + 1e-6f) << "it never swings back";
            last = turned.GetPose().Rotation.y;
        }
        EXPECT_NEAR(last, start.Rotation.y - 0.1f, 0.0005f);

        auto zoomed = RigAt(&Flat, 500.0f);
        (void)zoomed.Step(dt, { .WheelZoom = -0.22f }, {}, world);
        const f32 first = zoomed.GetDistance();
        EXPECT_LT(first, 499.0f);
        for (u32 i = 0; i < 72; ++i)
            (void)zoomed.Step(dt, {}, {}, world);
        EXPECT_NEAR(zoomed.GetDistance(), 500.0f * std::exp(-0.22f), 3.0f);

        // Let go while moving, the ground glides on a little; let go at rest, it stays.
        for (const bool moving : { true, false })
        {
            auto pulled = RigAt(&Flat, 500.0f);
            glm::vec2 hand{ 0.5f };
            for (u32 i = 0; i < 40; ++i)
            {
                if (moving || i < 10)
                    hand.x += 0.005f;
                (void)pulled.Step(dt, { .Pointer = hand, .Gesture = StrategyCameraGesture::Grab }, {}, world);
            }
            const auto released = pulled.GetPose().Position;
            for (u32 i = 0; i < 100; ++i)
                (void)pulled.Step(dt, { .Pointer = hand }, {}, world);
            const f32 glide = glm::length(pulled.GetPose().Position - released);
            EXPECT_GT(glide, moving ? 5.0f : -1.0f);
            EXPECT_LT(glide, moving ? 60.0f : 2.0f);
        }
    }

    TEST(StrategyCameraRig, NeitherGroundNorHandsEverPutItUnderTheGroundOrMakeItJump)
    {
        const auto world = WorldOf(&Rough);
        constexpr f32 dt = 1.0f / 60.0f;
        u32 raised = 0;
        f64 closest = 1e9;
        for (u32 seed = 0; seed < 24; ++seed)
        {
            std::mt19937 random(seed);
            const auto between = [&random](const f32 low, const f32 high)
            { return low + (high - low) * static_cast<f32>(random() >> 8) / static_cast<f32>(1u << 24); };
            auto rig = RigAt(&Rough, std::exp(between(std::log(20.0f), std::log(4'000.0f))), between(0.3f, 1.4f),
                             { between(-3'000.0f, 3'000.0f), between(-3'000.0f, 3'000.0f) });
            // LookFrom knows no ground: what it asks for can lie behind a hill, and the first step clears it.
            (void)rig.Step(dt, {}, {}, world);
            u32 left = 0;
            u32 mode = 0;
            glm::vec2 hand{ 0.5f };
            glm::vec2 way{ 0.0f };
            for (u32 frame = 0; frame < 400; ++frame)
            {
                const bool changed = left == 0;
                if (changed)
                {
                    mode = random() % 6;
                    left = 5 + random() % 55;
                    hand = { between(0.0f, 1.0f), between(0.0f, 1.0f) };
                    way = { between(-1.0f, 1.0f), between(-1.0f, 1.0f) };
                }
                --left;
                StrategyCameraIntent intent{ .Pointer = hand };
                switch (mode)
                {
                    case 0:
                        intent.Gesture = StrategyCameraGesture::Turn;
                        intent.Turn = way * 0.03f;
                        break;
                    case 1:
                        // A hand that let go before the pointer was somewhere else.
                        hand = glm::clamp(hand + way * 0.008f, 0.0f, 1.0f);
                        intent.Pointer = hand;
                        intent.Gesture = changed ? StrategyCameraGesture::None : StrategyCameraGesture::Grab;
                        break;
                    case 2:
                        intent.PanRate = way;
                        break;
                    case 3:
                        intent.WheelZoom = frame % 6 == 0 ? std::copysign(0.22f, way.x) : 0.0f;
                        break;
                    case 4:
                        intent.TurnRate = way.x;
                        intent.ZoomRate = way.y * 2.5f;
                        break;
                    default:
                        break;
                }
                const auto before = rig.GetPose();
                (void)rig.Step(dt, intent, {}, world);
                const auto& now = rig.GetPose();
                ASSERT_TRUE(std::isfinite(now.Position.x) && std::isfinite(now.Position.y) && std::isfinite(now.Position.z) && std::isfinite(now.Rotation.x));
                closest = std::min(closest, now.Position.y - Rough(now.Position.x, now.Position.z));
                raised += now.Position.y - Rough(now.Position.x, now.Position.z) < 3.0 ? 1u : 0u;
                // Fast is a share of the view, whatever was held and wherever the pointer was.
                EXPECT_LT(glm::length(now.Position - before.Position), 0.6f * std::max(rig.GetDistance(), 20.0f)) << "seed " << seed << " frame " << frame;
                EXPECT_LT(std::abs(now.Rotation.x - before.Rotation.x), glm::radians(6.0f)) << "seed " << seed << " frame " << frame;
            }
        }
        EXPECT_GE(closest, StrategyCameraRig::kClearance) << "the camera itself, before its near plane's radius";
        EXPECT_GT(raised, 20u) << "the ground was in the way often enough to mean something";
        RecordProperty("closest_to_ground_m", std::to_string(closest));
    }

    TEST(StrategyCameraRig, MovesOverRoughGroundWithoutBobbing)
    {
        const auto world = WorldOf(&Rough);
        auto rig = RigAt(&Rough, 60.0f, 1.0f, { 0.0f, 0.0f });
        std::vector<f64> camera;
        std::vector<f64> ground;
        for (u32 frame = 0; frame < 240; ++frame)
        {
            (void)rig.Step(1.0f / 60.0f, { .PanRate = { 0.0f, 1.0f } }, {}, world);
            const auto& pose = rig.GetPose();
            camera.push_back(pose.Position.y);
            const glm::vec3 focus = pose.Position + glm::quat(pose.Rotation) * glm::vec3(0.0f, 0.0f, -60.0f);
            ground.push_back(Rough(focus.x, focus.z));
        }
        // How hard a height shakes: its largest change of speed from frame to frame.
        const auto shake = [](const std::vector<f64>& heights)
        {
            f64 worst = 0.0;
            for (sizet i = 32; i < heights.size(); ++i)
                worst = std::max(worst, std::abs(heights[i] - 2.0 * heights[i - 1] + heights[i - 2]) * 3'600.0);
            return worst;
        };
        EXPECT_LT(shake(camera), 0.15 * shake(ground));
        EXPECT_GT(std::abs(camera.back() - camera[32]), 10.0) << "and it did follow the mountain";
        RecordProperty("camera_shake_mps2", std::to_string(shake(camera)));
        RecordProperty("ground_shake_mps2", std::to_string(shake(ground)));
    }

    TEST(StrategyCameraRig, RisesOverABuildingAndComesBackDownBehindIt)
    {
        // 12 m high, in the way of a camera that looks flat across the ground from 8 m.
        const std::array<StrategyCameraObstacle, 1> building{ { { { 0.0f, 106.0f, 0.0f }, { 8.0f, 6.0f, 6.0f } } } };
        const auto world = WorldOf(&Flat, building);
        StrategyCameraRig rig;
        rig.LookFrom(kMap, { 0.0f, 100.0f, 60.0f }, 0.0f, glm::radians(20.0f), 24.0f);
        const auto start = rig.GetPose();
        f32 highest = start.Position.y;
        f32 steepest = 0.0f;
        for (u32 frame = 0; frame < 600 && rig.GetPose().Position.z > -60.0f; ++frame)
        {
            const auto before = rig.GetPose();
            (void)rig.Step(1.0f / 60.0f, { .PanRate = { 0.0f, 1.0f } }, {}, world);
            const auto& now = rig.GetPose();
            const bool over = std::abs(now.Position.x) < 8.0f && std::abs(now.Position.z) < 6.0f;
            EXPECT_TRUE(!over || now.Position.y > 112.0f + 1.0f) << "inside the building at z " << now.Position.z;
            highest = std::max(highest, now.Position.y);
            steepest = std::max(steepest, std::abs(now.Position.y - before.Position.y));
        }
        EXPECT_LT(rig.GetPose().Position.z, -59.0f);
        EXPECT_GT(highest, 113.0f);
        EXPECT_LT(steepest, 0.8f) << "it rises before it gets there, not in one step";
        EXPECT_NEAR(rig.GetPose().Position.y, start.Position.y, 1.0f);
        EXPECT_NEAR(rig.GetPose().Rotation.x, start.Rotation.x, glm::radians(2.0f));

        // A building can be what the player holds.
        StrategyCameraRig turning;
        turning.LookFrom(kMap, { 0.0f, 106.0f, 6.0f }, 0.0f, 0.6f, 60.0f);
        (void)turning.Step(1.0f / 60.0f, { .Gesture = StrategyCameraGesture::Turn }, {}, world);
        ASSERT_TRUE(turning.GetAnchor());
        EXPECT_NEAR(turning.GetAnchor()->z, 6.0f, 0.1f) << "its wall, not the ground behind it";
    }

    TEST(StrategyCameraRig, TheTiltFollowsTheDistanceAndKeepsWhatThePlayerChose)
    {
        const auto world = WorldOf(&Flat);
        const auto settle = [&world](StrategyCameraRig& rig, const StrategyCameraIntent& intent, const u32 frames)
        {
            for (u32 i = 0; i < frames; ++i)
                (void)rig.Step(1.0f / 60.0f, intent, {}, world);
            for (u32 i = 0; i < 60; ++i)
                (void)rig.Step(1.0f / 60.0f, {}, {}, world);
            return -Degrees(rig.GetPose().Rotation.x);
        };
        auto rig = RigAt(&Flat, 500.0f);
        const f64 fromAfar = settle(rig, { .ZoomRate = 2.5f }, 90);
        const f64 closeUp = settle(rig, { .ZoomRate = -2.5f }, 240);
        EXPECT_GT(fromAfar, 72.0) << "a map from far away";
        EXPECT_LT(closeUp, 32.0) << "across the slope close up";
        EXPECT_NEAR(settle(rig, { .ZoomRate = 2.5f }, 240), 78.0, 1.0) << "and back, without drifting";

        // Straight down stays straight down at every distance.
        auto map = RigAt(&Flat, 500.0f);
        for (u32 i = 0; i < 30; ++i)
            (void)map.Step(1.0f / 60.0f, { .Gesture = StrategyCameraGesture::Turn, .Turn = { 0.0f, 0.05f } }, {}, world);
        EXPECT_NEAR(settle(map, {}, 1), StrategyCameraRig::kMaxPitchDegrees, 0.1);
        EXPECT_NEAR(settle(map, { .ZoomRate = -2.5f }, 120), StrategyCameraRig::kMaxPitchDegrees, 0.5);
        EXPECT_NEAR(settle(map, { .ZoomRate = 2.5f }, 240), StrategyCameraRig::kMaxPitchDegrees, 0.5);
    }

    TEST(StrategyCameraRig, StaysOnTheMapAndAPointerNearTheHorizonNeverThrowsIt)
    {
        const auto world = WorldOf(&Flat);
        const auto focusOf = [](const StrategyCameraRig& rig)
        {
            const auto& pose = rig.GetPose();
            const glm::vec3 forward = glm::quat(pose.Rotation) * glm::vec3(0.0f, 0.0f, -1.0f);
            return pose.Position + forward * ((100.0f - pose.Position.y) / forward.y);
        };
        auto rig = RigAt(&Flat, 1'000.0f);
        for (u32 i = 0; i < 1'200; ++i)
            (void)rig.Step(1.0f / 60.0f, { .PanRate = { 1.0f, 1.0f } }, {}, world);
        EXPECT_LE(focusOf(rig).x, kMap.MaxFocus.x + 1.0f);
        EXPECT_GE(focusOf(rig).z, kMap.MinFocus.y - 1.0f);
        for (u32 i = 0; i < 200; ++i)
            (void)rig.Step(1.0f / 60.0f, { .Pointer = { 0.1f, 0.9f }, .WheelZoom = i % 6 == 0 ? 0.22f : 0.0f }, {}, world);
        // Zooming out at a corner of the screen. The tilt changes on the way, so the middle of the
        // view can end a little beside where the rig keeps it: a share of the distance, not more.
        const f32 beside = 0.02f * rig.GetDistance();
        EXPECT_LE(focusOf(rig).x, kMap.MaxFocus.x + beside);
        EXPECT_GE(focusOf(rig).z, kMap.MinFocus.y - beside);
        EXPECT_LE(rig.GetDistance(), kMap.MaxDistance + 1.0f);

        // Looking flat across the ground with the pointer at the very top: sky, or ground miles away.
        for (const auto gesture : { StrategyCameraGesture::None, StrategyCameraGesture::Turn, StrategyCameraGesture::Grab })
        {
            auto flat = RigAt(&Flat, 200.0f, glm::radians(StrategyCameraRig::kMinPitchDegrees));
            glm::vec2 hand{ 0.5f, 0.02f };
            for (u32 i = 0; i < 60; ++i)
            {
                const auto before = flat.GetPose().Position;
                StrategyCameraIntent intent{ .Pointer = hand, .Gesture = gesture };
                if (gesture == StrategyCameraGesture::None)
                    intent.WheelZoom = i % 6 == 0 ? -0.22f : 0.0f;
                else if (gesture == StrategyCameraGesture::Turn)
                    intent.Turn = { 0.02f, 0.0f };
                else
                    hand.y += 0.01f;
                (void)flat.Step(1.0f / 60.0f, intent, {}, world);
                EXPECT_LT(glm::length(flat.GetPose().Position - before), 60.0f) << static_cast<int>(gesture) << " frame " << i;
            }
        }
    }

    TEST(StrategyCameraRig, GrabbingNearTheTopWhileZoomingInNeverJumps)
    {
        const auto world = WorldOf(&Flat);
        constexpr f32 dt = 1.0f / 60.0f;
        // Tilt down at distance (m_Tilt < 0), then grab near the top of the screen and zoom in:
        // lowering the pitch along PitchAt must never drop the eye below the anchor or teleport it.
        auto rig = RigAt(&Flat, 2'000.0f, glm::radians(25.8f));
        (void)rig.Step(dt, { .Gesture = StrategyCameraGesture::Turn, .Turn = { 0.0f, -0.001f } }, {}, world);
        for (u32 i = 0; i < 30; ++i)
            (void)rig.Step(dt, {}, {}, world);

        constexpr glm::vec2 top{ 0.5f, 0.05f };
        (void)rig.Step(dt, { .Pointer = top, .Gesture = StrategyCameraGesture::Grab }, {}, world);
        ASSERT_TRUE(rig.GetAnchor());
        const glm::vec3 anchor = *rig.GetAnchor();
        for (u32 i = 0; i < 180; ++i)
        {
            const auto before = rig.GetPose().Position;
            const f32 wheel = i % 3 == 0 ? -0.22f : 0.0f;
            (void)rig.Step(dt, { .Pointer = top, .Gesture = StrategyCameraGesture::Grab, .WheelZoom = wheel }, {}, world);
            const auto& now = rig.GetPose().Position;
            ASSERT_TRUE(std::isfinite(now.x) && std::isfinite(now.y) && std::isfinite(now.z));
            EXPECT_GT(now.y, anchor.y) << "frame " << i;
            EXPECT_LT(glm::length(now - before), 0.3f * std::max(rig.GetDistance(), 20.0f)) << "frame " << i;
        }
        EXPECT_LT(rig.GetDistance(), 250.0f);

        // Releasing the grab must not fling the camera from a spurious grab velocity.
        for (u32 i = 0; i < 20; ++i)
        {
            const auto before = rig.GetPose().Position;
            (void)rig.Step(dt, { .Pointer = top }, {}, world);
            EXPECT_LT(glm::length(rig.GetPose().Position - before), 0.1f * std::max(rig.GetDistance(), 20.0f)) << "release frame " << i;
        }
    }

    // ---- What the hands mean --------------------------------------------------------------

    namespace
    {
        [[nodiscard]] StrategyCameraSample Hands(const glm::vec2 viewport = { 1920.0f, 1080.0f })
        {
            StrategyCameraSample sample;
            sample.Viewport = viewport;
            sample.Pointer = viewport * 0.5f;
            sample.OverWorld = true;
            sample.Keyboard = true;
            return sample;
        }
    } // namespace

    TEST(StrategyCameraControls, ATurnIsAShareOfTheScreenAndAClickTurnsNothing)
    {
        const auto drag = [](const glm::vec2 viewport, const glm::vec2 share, const StrategyCameraOptions& options = {})
        {
            StrategyCameraControls controls;
            auto sample = Hands(viewport);
            (void)controls.Read(sample, options);
            sample.TurnButton = true;
            glm::vec2 turned = controls.Read(sample, options).Turn;
            EXPECT_EQ(controls.GetGesture(), StrategyCameraGesture::Turn);
            EXPECT_FALSE(controls.HoldsPointer()) << "pressed, not moved yet";
            for (u32 i = 0; i < 50; ++i)
            {
                sample.Pointer += share * viewport.y / 50.0f;
                turned += controls.Read(sample, options).Turn;
            }
            EXPECT_TRUE(controls.HoldsPointer());
            sample.TurnButton = false;
            (void)controls.Read(sample, options);
            EXPECT_FALSE(controls.HoldsPointer());
            return turned;
        };
        const glm::vec2 hd = drag({ 1920.0f, 1080.0f }, { 0.5f, 0.2f });
        const glm::vec2 uhd = drag({ 3840.0f, 2160.0f }, { 0.5f, 0.2f });
        EXPECT_NEAR(hd.x, glm::half_pi<f32>(), 0.001f) << "half a screen height is a quarter turn, to the right";
        EXPECT_NEAR(hd.y, glm::radians(20.0f), 0.001f) << "and down is down";
        EXPECT_NEAR(uhd.x, hd.x, 0.001f);
        EXPECT_NEAR(uhd.y, hd.y, 0.001f);
        const glm::vec2 changed = drag({ 1920.0f, 1080.0f }, { 0.5f, 0.2f }, { .TurnSpeed = 2.0f, .InvertTurn = true, .InvertTilt = true });
        EXPECT_NEAR(changed.x, -2.0f * hd.x, 0.002f);
        EXPECT_NEAR(changed.y, -2.0f * hd.y, 0.002f);

        StrategyCameraControls controls;
        auto sample = Hands();
        (void)controls.Read(sample);
        sample.TurnButton = true;
        (void)controls.Read(sample);
        sample.Pointer += 1.0f; // a hand that shook
        EXPECT_FLOAT_EQ(controls.Read(sample).Turn.x, 0.0f);
        EXPECT_FALSE(controls.HoldsPointer());
    }

    TEST(StrategyCameraControls, AGestureStartsOnTheWorldAndEndsWithItsButton)
    {
        StrategyCameraControls controls;
        auto sample = Hands();
        sample.OverWorld = false; // on a panel
        sample.TurnButton = true;
        EXPECT_EQ(controls.Read(sample).Gesture, StrategyCameraGesture::None);
        sample.OverWorld = true; // moved off it with the button held
        EXPECT_EQ(controls.Read(sample).Gesture, StrategyCameraGesture::None);
        sample.TurnButton = false;
        (void)controls.Read(sample);

        sample.TurnButton = true;
        sample.Pointer = { 480.0f, 270.0f };
        (void)controls.Read(sample);
        sample.OverWorld = false; // the pointer runs on, over a panel and past the window
        sample.Pointer = { -900.0f, 270.0f };
        const auto intent = controls.Read(sample);
        EXPECT_EQ(intent.Gesture, StrategyCameraGesture::Turn);
        EXPECT_NEAR(intent.Pointer.x, 0.25f, 1e-5f) << "it holds the place where the button went down";
        EXPECT_NEAR(intent.Pointer.y, 0.25f, 1e-5f);
        sample.GrabButton = true;
        EXPECT_EQ(controls.Read(sample).Gesture, StrategyCameraGesture::Turn) << "the first button keeps the camera";

        // Given back (a menu opened) and still pressed: nothing starts by itself.
        controls.Release();
        EXPECT_FALSE(controls.HoldsPointer());
        sample.OverWorld = true;
        EXPECT_EQ(controls.Read(sample).Gesture, StrategyCameraGesture::None);
    }

    TEST(StrategyCameraControls, TheEdgeWaitsUntilThePointerHasBeenAwayFromIt)
    {
        StrategyCameraControls controls;
        auto sample = Hands();
        sample.Pointer = { 1919.0f, 540.0f };
        EXPECT_FLOAT_EQ(controls.Read(sample).PanRate.x, 0.0f) << "the pointer was there already when the game opened";
        sample.Pointer.x = 960.0f;
        (void)controls.Read(sample);
        sample.Pointer.x = 1919.0f;
        EXPECT_NEAR(controls.Read(sample).PanRate.x, 1.0f, 1e-4f);
        sample.Pointer = { 960.0f, 0.0f };
        EXPECT_FLOAT_EQ(controls.Read(sample).PanRate.y, 1.0f) << "up is forward";

        // A drag that ends at the edge.
        sample.Pointer = { 960.0f, 540.0f };
        sample.GrabButton = true;
        (void)controls.Read(sample);
        sample.Pointer.x = 1919.0f;
        EXPECT_FLOAT_EQ(controls.Read(sample).PanRate.x, 0.0f);
        sample.GrabButton = false;
        EXPECT_FLOAT_EQ(controls.Read(sample).PanRate.x, 0.0f);
        EXPECT_FLOAT_EQ(controls.Read(sample).PanRate.x, 0.0f);
        sample.Pointer.x = 1'000.0f;
        (void)controls.Read(sample);
        sample.Pointer.x = 1919.0f;
        EXPECT_NEAR(controls.Read(sample).PanRate.x, 1.0f, 1e-4f);
        sample.OverWorld = false;
        EXPECT_FLOAT_EQ(controls.Read(sample).PanRate.x, 0.0f) << "a panel at the edge is not the edge";

        // A turn that started at the edge: on its last frame the hand had run on to the middle of the
        // screen, then the pointer is back at the edge.
        sample.OverWorld = true;
        sample.TurnButton = true;
        (void)controls.Read(sample);
        sample.Pointer.x = 900.0f;
        (void)controls.Read(sample);
        sample.TurnButton = false;
        EXPECT_FLOAT_EQ(controls.Read(sample).PanRate.x, 0.0f);
        sample.Pointer.x = 1919.0f;
        EXPECT_FLOAT_EQ(controls.Read(sample).PanRate.x, 0.0f);
    }

    TEST(StrategyCameraControls, WheelAndKeysGoToWhoHasThem)
    {
        StrategyCameraControls controls;
        auto sample = Hands();
        sample.WheelTotal = 512.0; // turned before this camera existed
        EXPECT_FLOAT_EQ(controls.Read(sample).WheelZoom, 0.0f);
        sample.WheelTotal += 1.0;
        EXPECT_LT(controls.Read(sample).WheelZoom, -0.1f) << "away from the player comes nearer";
        sample.WheelTotal += 1.0;
        sample.WheelTaken = true;
        EXPECT_FLOAT_EQ(controls.Read(sample).WheelZoom, 0.0f);
        sample.WheelTaken = false;
        EXPECT_FLOAT_EQ(controls.Read(sample).WheelZoom, 0.0f) << "what a panel used does not come back";

        sample.Right = 1.0f;
        sample.TurnRight = -1.0f;
        sample.ZoomOut = 1.0f;
        auto intent = controls.Read(sample);
        EXPECT_FLOAT_EQ(intent.PanRate.x, 1.0f);
        EXPECT_LT(intent.TurnRate, 0.0f);
        EXPECT_GT(intent.ZoomRate, 0.0f);
        sample.Keyboard = false; // a name is being typed
        sample.WheelTotal += 1.0;
        intent = controls.Read(sample);
        EXPECT_FLOAT_EQ(intent.PanRate.x, 0.0f);
        EXPECT_FLOAT_EQ(intent.TurnRate, 0.0f);
        EXPECT_FLOAT_EQ(intent.ZoomRate, 0.0f);
        EXPECT_LT(intent.WheelZoom, 0.0f) << "the mouse still works";
    }
} // namespace OloEngine::Tests
