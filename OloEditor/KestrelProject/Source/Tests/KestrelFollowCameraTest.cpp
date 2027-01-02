// OLO_TEST_LAYER: Functional

// The camera that follows somebody (issue #2370). First its rig alone: calm at every speed and frame
// rate, never in anything, never without them. Then the running game: it stays with a guest in the
// queue, on the lift, down the run and at the restaurant's door, ends when they go home, when what is
// followed is taken away or when the player moves the camera, and the game knows nothing of it. What
// it looks like is KestrelFollowVisualEvidenceTest's.

#include "OloEnginePCH.h"

#include "KestrelFollowTestSupport.h"
#include "KestrelSceneSession.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Patrol/KestrelPatrolComponent.h"
#include "Kestrel/Picture/PictureMode.h"
#include "Kestrel/Playtest/HiddenInterface.h"
#include "Kestrel/Presentation/FollowCamera.h"
#include "Kestrel/Presentation/FollowRig.h"
#include "Kestrel/Presentation/ResortSound.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"

#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/SyntheticInput.h"
#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <fstream>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace FC = FollowCamera;
    using Follow::Around;
    using Follow::Rig;
    using Follow::Subject;
    using Follow::View;

    namespace
    {
        constexpr f32 kFrame = kFollowFrame;

        // ── The rig alone ───────────────────────────────────────────────────

        // Down a slope of one in four in linked turns, `metres` a second.
        Subject Skiing(const f32 seconds, const f32 metres)
        {
            const f32 down = metres * seconds, turn = 0.18f * down;
            Subject subject;
            subject.At = { 6.0f * std::sin(turn), 500.0f - 0.25f * down, down };
            subject.Looks = glm::normalize(glm::vec3(6.0f * 0.18f * std::cos(turn), 0.0f, 1.0f));
            return subject;
        }

        const auto kSlope = [](const glm::vec2 at) -> std::optional<f32>
        { return 500.0f - 0.25f * at.y; };

        // Radians between the middle of the picture and them.
        f32 AwayFromMiddle(const Follow::Pose& pose, const glm::vec3& at)
        {
            return std::acos(std::clamp(glm::dot(pose.Forward(), glm::normalize(at - pose.Position)), -1.0f, 1.0f));
        }

        Around OnTheSlope()
        {
            Around around;
            around.Ground = kSlope;
            return around;
        }
    } // namespace

    TEST(KestrelFollowRig, ThePathIsTheSameAtEveryFrameRate)
    {
        std::vector<Follow::Pose> ends;
        for (const u32 rate : { 30u, 60u, 144u })
        {
            Rig rig;
            rig.Begin(Skiing(0.0f, 12.0f));
            const f32 dt = 1.0f / static_cast<f32>(rate);
            for (u32 i = 1; i <= 8 * rate; ++i)
            {
                const Subject now = Skiing(static_cast<f32>(i) * dt, 12.0f);
                (void)rig.Step(dt, &now, {}, OnTheSlope());
            }
            ends.push_back(rig.Get());
        }
        for (const auto& end : ends)
        {
            EXPECT_LT(glm::distance(end.Position, ends[1].Position), 0.15f);
            EXPECT_NEAR(end.Yaw, ends[1].Yaw, 0.03f);
        }
    }

    // At the pace of life they stand still in the picture while they turn; at the clock's speeds, where a run
    // takes a second, they are well inside it all the same and the view does not swing.
    TEST(KestrelFollowRig, TheyStayInThePictureAndTheViewIsCalmAtEverySpeed)
    {
        for (const f32 faster : { 1.0f, 10.0f, 60.0f, 600.0f })
        {
            SCOPED_TRACE(faster);
            Rig rig;
            rig.Begin(Skiing(0.0f, 12.0f));
            (void)rig.Step(kFrame, nullptr, {}, OnTheSlope());
            f32 yaw = rig.Get().Yaw, most = 0.0f, swing = 0.0f;
            glm::vec3 last(0.0f), velocity(0.0f);
            f32 jolt = 0.0f;
            for (u32 i = 1; i <= 600; ++i)
            {
                // Down to the valley and up again at once, as guests do at those speeds.
                const f32 along = std::fmod(static_cast<f32>(i) * kFrame * 12.0f * faster, 1'200.0f);
                const Subject now = Skiing(along, 1.0f);
                const auto pose = rig.Step(kFrame, &now, {}, OnTheSlope());
                most = std::max(most, AwayFromMiddle(pose, now.At + glm::vec3(0.0f, 1.0f, 0.0f)));
                swing = std::max(swing, std::abs(std::remainder(pose.Yaw - yaw, 6.2831853f)) / kFrame);
                yaw = pose.Yaw;
                // In the frame of whoever is followed: what shakes there shakes in the picture.
                const glm::vec3 from = pose.Position - now.At, moved = from - last;
                if (i > 2 && faster <= 1.0f)
                    jolt = std::max(jolt, glm::distance(moved, velocity));
                last = from;
                velocity = moved;
            }
            EXPECT_LT(most, 0.38f) << "half the picture's height is 0.39";
            EXPECT_LT(swing, 1.7f) << "radians a second";
            EXPECT_LT(jolt, 0.02f) << "metres from one frame to the next";
        }
    }

    TEST(KestrelFollowRig, WhereNothingMovesThePictureStandsStill)
    {
        for (const View view : { View::Behind, View::Eyes })
        {
            Rig rig;
            Subject waiting = Skiing(0.0f, 1.0f);
            rig.Begin(waiting);
            rig.Show(view);
            for (u32 i = 0; i < 300; ++i)
                (void)rig.Step(kFrame, &waiting, {}, OnTheSlope());
            const auto before = rig.Get();
            for (u32 i = 0; i < 60; ++i)
            {
                // Shuffling from one foot to the other in a queue.
                waiting.At.x += i % 2 == 0 ? 0.004f : -0.004f;
                (void)rig.Step(kFrame, &waiting, {}, OnTheSlope());
            }
            EXPECT_LT(glm::distance(rig.Get().Position, before.Position), 0.02f);
            EXPECT_NEAR(rig.Get().Yaw, before.Yaw, 1.0e-3f);
            // In a hut: nobody to see, and the camera behind them waits where it is.
            if (view == View::Eyes)
                continue;
            for (u32 i = 0; i < 600; ++i)
                (void)rig.Step(kFrame, nullptr, {}, OnTheSlope());
            EXPECT_LT(glm::distance(rig.Get().Position, before.Position), 0.02f);
        }
    }

    TEST(KestrelFollowRig, TheWheelChangesTheDistanceAndTheMouseTurns)
    {
        Rig rig;
        const Subject waiting = Skiing(0.0f, 1.0f);
        rig.Begin(waiting);
        const auto settle = [&](const Follow::Hands& first)
        {
            (void)rig.Step(kFrame, &waiting, first, OnTheSlope());
            for (u32 i = 0; i < 300; ++i)
                (void)rig.Step(kFrame, &waiting, {}, OnTheSlope());
            return rig.Get();
        };
        const auto at = [&](const Follow::Pose& pose)
        { return glm::distance(pose.Position, waiting.At + glm::vec3(0.0f, waiting.Middle, 0.0f)); };
        const auto before = settle({});
        const auto away = settle({ {}, 1.0f });
        EXPECT_NEAR(at(away) / at(before), std::exp(1.0f), 0.15f);
        EXPECT_LT(at(settle({ {}, -9.0f })), 3.0f);
        EXPECT_GE(at(rig.Get()), 1.5f) << "not into their back";
        const f32 yaw = rig.Get().Yaw;
        const auto turned = settle({ { 1.2f, 0.0f }, 0.0f });
        EXPECT_NEAR(std::remainder(turned.Yaw - yaw, 6.2831853f), -1.2f, 0.01f) << "to the right";
        EXPECT_GT(settle({ { 0.0f, 0.5f }, 0.0f }).Pitch, turned.Pitch + 0.3f) << "from higher up";
    }

    // Through a wood, past a hut, over a bank and through a crowd, in both views.
    TEST(KestrelFollowRig, ItIsNeverInTheGroundATreeAHouseOrAHead)
    {
        const auto ground = [](const glm::vec2 at) -> std::optional<f32>
        { return 500.0f - 0.25f * at.y + 1.5f * std::sin(at.y * 0.21f) + 1.2f * std::sin(at.x * 0.3f); };
        std::vector<Follow::Cone> trees;
        std::vector<glm::vec3> heads;
        for (i32 i = 0; i < 120; ++i)
        {
            const f32 side = i % 2 == 0 ? 1.0f : -1.0f;
            const glm::vec2 at(side * (8.5f + static_cast<f32>(i % 5)), 3.0f * static_cast<f32>(i));
            trees.push_back({ { at.x, *ground(at), at.y }, 14.0f, 2.0f });
            const glm::vec2 stands(side * 2.5f, 4.0f * static_cast<f32>(i) + 1.0f);
            heads.push_back({ stands.x, *ground(stands), stands.y });
        }
        const std::array<Follow::Box, 1> houses{ { { { -11.0f, *ground({ -11.0f, 150.0f }) + 3.0f, 150.0f }, { 4.0f, 5.0f, 6.0f }, 0.4f } } };
        for (const f32 turned : { 0.0f, 1.5f, 3.0f, -1.0f })
        {
            for (const f32 faster : { 1.0f, 8.0f })
            {
                // Once round through their eyes and back: the view changes every two seconds.
                const bool changes = turned < 0.0f;
                SCOPED_TRACE(std::format("turned {}, {} times as fast", turned, faster));
                Rig rig;
                const auto there = [&](const f32 seconds)
                {
                    Subject subject = Skiing(seconds * faster, 10.0f);
                    subject.At.y = *ground({ subject.At.x, subject.At.z });
                    return subject;
                };
                rig.Begin(there(0.0f));
                for (u32 i = 1; i < 60 * 30 && there(static_cast<f32>(i) * kFrame).At.z < 330.0f; ++i)
                {
                    const Subject now = there(static_cast<f32>(i) * kFrame);
                    if (changes && i % 120 == 0)
                        rig.Show(i % 240 == 0 ? View::Behind : View::Eyes);
                    const auto pose = rig.Step(kFrame, &now, { { i == 1 && !changes ? turned : 0.0f, 0.0f }, 0.0f }, { ground, houses, trees, heads });
                    const glm::vec3 eye = pose.Position;
                    ASSERT_GT(eye.y, *ground({ eye.x, eye.z }) + 0.49f) << i;
                    for (const auto& tree : trees)
                    {
                        const f32 up = (eye.y - tree.Foot.y) / tree.Height;
                        const f32 crown = up > 0.0f && up < 1.0f ? tree.Radius * (1.0f - up) : 0.0f;
                        ASSERT_GT(glm::distance(glm::vec2(eye.x, eye.z), glm::vec2(tree.Foot.x, tree.Foot.z)), crown) << i;
                    }
                    // Their own way through the crowd is as close as they go.
                    for (const auto& feet : heads)
                        ASSERT_FALSE(!changes && glm::distance(glm::vec2(eye.x, eye.z), glm::vec2(feet.x, feet.z)) < 0.35f && eye.y > feet.y && eye.y < feet.y + 1.9f) << i;
                    const glm::vec3 from = eye - houses[0].Centre;
                    const f32 c = std::cos(houses[0].Heading), s = std::sin(houses[0].Heading);
                    ASSERT_FALSE(std::abs(c * from.x - s * from.z) < 4.0f && std::abs(from.y) < 5.0f && std::abs(s * from.x + c * from.z) < 6.0f) << i;
                }
            }
        }
    }

    // A tow passes its towers within arm's reach, and the camera goes past them too.
    TEST(KestrelFollowRig, ATowerBesideTheWayDoesNotShutItIn)
    {
        TArray<Follow::Box> towers;
        for (i32 i = 1; i < 6; ++i)
            towers.Add({ { -1.0f, 503.0f, 20.0f * static_cast<f32>(i) }, { 0.6f, 3.5f, 0.6f }, 0.0f });
        Around around;
        around.Ground = [](glm::vec2) -> std::optional<f32>
        { return 500.0f; };
        around.Boxes = { towers.GetData(), static_cast<sizet>(towers.Num()) };
        const auto there = [](const f32 seconds)
        {
            Subject subject;
            subject.At = { 0.0f, 500.0f, 3.0f * seconds };
            subject.Above = 0.12f;
            subject.Aside = 0.4f;
            return subject;
        };
        Rig rig;
        rig.Begin(there(0.0f));
        for (u32 i = 1; i < 60 * 30; ++i)
        {
            const Subject now = there(static_cast<f32>(i) * kFrame);
            const auto& pose = rig.Step(kFrame, &now, {}, around);
            ASSERT_GT(glm::distance(pose.Position, now.At), 5.0f) << i;
            ASSERT_LT(pose.Pitch, 0.4f) << i << ": it looks down on their head";
            ASSERT_GT(pose.Position.x, 1.5f) << i << ": on the side away from the towers";
        }
    }

    TEST(KestrelFollowRig, WhileTheyAreInsideItWaitsOutsideAndDoesNotFaceTheWall)
    {
        const Subject at = Skiing(0.0f, 0.0f);
        Rig rig;
        rig.Begin(at);
        rig.Show(View::Eyes);
        for (u32 i = 0; i < 120; ++i)
            (void)rig.Step(kFrame, &at, {}, OnTheSlope());
        ASSERT_LT(glm::distance(rig.Get().Position, at.At), 2.0f) << "control: at their eyes";
        for (u32 i = 0; i < 120; ++i)
            (void)rig.Step(kFrame, nullptr, {}, OnTheSlope());
        EXPECT_GT(glm::distance(rig.Get().Position, at.At), 4.0f);
        for (u32 i = 0; i < 120; ++i)
            (void)rig.Step(kFrame, &at, {}, OnTheSlope());
        EXPECT_LT(glm::distance(rig.Get().Position, at.At), 2.0f) << "and through their eyes again";
    }

    // Up to a wall, out of a door, over a bank under a roof, and straight from one place to another.
    TEST(KestrelFollowRig, WhateverIsShownIsInNoHouse)
    {
        const auto level = [](glm::vec2) -> std::optional<f32>
        { return 0.0f; };
        const auto isIn = [](const Follow::Box& box, const glm::vec3& at)
        { return glm::all(glm::lessThan(glm::abs(at - box.Centre), box.Half)); };
        const std::array<Follow::Box, 1> house{ { { { 0.0f, 5.5f, 0.0f }, { 4.9f, 5.5f, 4.6f }, 0.0f } } };
        const Around village{ level, house, {}, {} };
        for (const View view : { View::Behind, View::Eyes })
        {
            SCOPED_TRACE(view == View::Eyes ? "eyes" : "behind");
            // Walks up to it and stands a hand's breadth before it.
            const auto walks = [](const f32 seconds)
            {
                Subject subject;
                subject.At = { 0.0f, 0.0f, std::min(-12.0f + 1.4f * seconds, -4.7f) };
                return subject;
            };
            Rig rig;
            rig.Begin(walks(0.0f));
            rig.Show(view);
            for (u32 i = 1; i < 600; ++i)
            {
                const Subject now = walks(static_cast<f32>(i) * kFrame);
                ASSERT_FALSE(isIn(house[0], rig.Step(kFrame, &now, {}, village).Position)) << i;
            }
            // Stands in the door and looks out.
            Subject leaves;
            leaves.At = { 4.5f, 0.6f, 2.19f };
            leaves.Looks = { 1.0f, 0.0f, 0.0f };
            rig.Begin(leaves);
            rig.Show(view);
            for (u32 i = 0; i < 300; ++i)
                ASSERT_FALSE(isIn(house[0], rig.Step(kFrame, &leaves, {}, village).Position)) << i;
        }
        // Raised over a bank it would be under a roof.
        const std::array<Follow::Box, 1> roof{ { { { 0.0f, 6.0f, -5.8f }, { 1.0f, 2.0f, 1.0f }, 0.0f } } };
        const Around bank{ [](const glm::vec2 at) -> std::optional<f32>
                           { return at.y < -4.8f ? 4.0f : 0.0f; },
                           roof,
                           {},
                           {} };
        const Subject stands;
        Rig rig;
        rig.Begin(stands);
        for (u32 i = 0; i < 300; ++i)
            ASSERT_FALSE(isIn(roof[0], rig.Step(kFrame, &stands, {}, bank).Position)) << i;
        // From one clear place to another with the house between.
        const Follow::Pose from{ { -20.0f, 3.0f, 0.0f }, 0.0f, 0.0f }, to{ { 20.0f, 3.0f, 0.0f }, 0.0f, 0.0f };
        ASSERT_TRUE(isIn(house[0], Between(from, to, 0.5f).Position)) << "control";
        for (i32 i = 0; i <= 100; ++i)
            ASSERT_FALSE(isIn(house[0], Follow::ClearOf(Between(from, to, 0.01f * static_cast<f32>(i)).Position, village))) << i;
    }

    TEST(KestrelFollowRig, AWallRightBehindThemAndAWireLowOverTheSnow)
    {
        const auto level = [](glm::vec2) -> std::optional<f32>
        { return 500.0f; };
        // They look along +Z, and a wall taller than they are is 0.3 m behind their back.
        const std::array<Follow::Box, 1> wall{ { { { 0.0f, 503.0f, -1.3f }, { 8.0f, 4.0f, 1.0f }, 0.0f } } };
        Subject at;
        at.At = { 0.0f, 500.0f, 0.0f };
        Rig rig;
        rig.Begin(at);
        for (u32 i = 0; i < 300; ++i)
        {
            const glm::vec3 eye = rig.Step(kFrame, &at, {}, { level, wall, {}, {} }).Position;
            ASSERT_FALSE(eye.z < -0.3f && eye.z > -2.3f && eye.y < 507.0f) << i << ": in the wall";
        }
        // A bar whose foot is below the snow, through its eyes.
        at.At.y = 497.0f;
        rig.Begin(at);
        rig.Show(View::Eyes);
        for (u32 i = 0; i < 120; ++i)
            (void)rig.Step(kFrame, &at, {}, { level, {}, {}, {} });
        EXPECT_GT(rig.Get().Position.y, 500.4f);
    }

    TEST(KestrelFollowRig, ThroughTheirEyesOnlyAsLongAsOneCanLook)
    {
        Rig rig;
        rig.Begin(Skiing(0.0f, 12.0f));
        rig.Show(View::Eyes);
        f32 along = 0.0f;
        const auto ski = [&](const f32 speed, const u32 frames)
        {
            for (u32 i = 0; i < frames; ++i)
            {
                along += speed * kFrame;
                const Subject now = Skiing(along, 1.0f);
                (void)rig.Step(kFrame, &now, {}, OnTheSlope());
                // On the way there and back it goes over the head.
                const glm::vec3 head = now.At + glm::vec3(0.0f, 1.6f, 0.0f);
                EXPECT_GT(glm::distance(rig.Get().Position, head), 0.25f) << i;
            }
            return glm::distance(rig.Get().Position, Skiing(along, 1.0f).At);
        };
        EXPECT_LT(ski(12.0f, 120), 2.0f);
        EXPECT_GT(ski(700.0f, 120), 20.0f) << "nobody can look through the eyes of somebody that fast";
        EXPECT_EQ(rig.Shown(), View::Eyes) << "and it is what the player chose";
        EXPECT_LT(ski(12.0f, 300), 2.0f) << "slower again";
    }

    // ── In the running game ─────────────────────────────────────────────────

    namespace
    {
        bool IsSkiing(const Guests::Guest& guest)
        {
            return guest.Act == Guests::Activity::Skiing;
        }

        // Nothing the camera could be in, as the game has it.
        void ExpectClear(const Scene& scene, const glm::vec3& eye, const std::string& when)
        {
            const auto& site = *Construction::Find(scene);
            if (const auto ground = Construction::ReadDrawnHeight(scene, site, { eye.x, eye.z }))
                EXPECT_GT(eye.y, *ground + 0.45f) << when;
            for (const auto& record : site.Records)
            {
                if (!record.Present || record.Kind != Construction::Kind::Building)
                    continue;
                const glm::vec3 from = eye - record.Center;
                const f32 c = std::cos(record.TargetHeight), s = std::sin(record.TargetHeight);
                EXPECT_FALSE(std::abs(c * from.x - s * from.z) < 0.5f * record.Size.x && std::abs(from.y) < 0.5f * record.Size.y &&
                             std::abs(s * from.x + c * from.z) < 0.5f * record.Size.z)
                    << when << ": in a building";
            }
            TArray<Construction::StandingTree> trees;
            (void)Construction::ReadStandingTrees(scene, site, { eye.x, eye.z }, 4.0f, trees);
            for (const auto& tree : trees)
            {
                const f32 up = (eye.y - tree.Foot.y) / tree.Height;
                if (up > 0.0f && up < 1.0f)
                    EXPECT_GT(glm::distance(glm::vec2(eye.x, eye.z), glm::vec2(tree.Foot.x, tree.Foot.z)), tree.Crown * (1.0f - up)) << when << ": in a tree";
            }
        }

        const ScenePresentationOverride& Shown(const Scene& scene)
        {
            const auto* shown = scene.GetPresentationOverride();
            EXPECT_NE(shown, nullptr);
            static const ScenePresentationOverride none;
            return shown ? *shown : none;
        }

        glm::vec3 GameEye(Scene& scene)
        {
            return scene.RebasedToAbsolute(glm::vec3(scene.ComputeWorldTransform(scene.GetPrimaryCameraEntity())[3]));
        }

        // Waits until somebody is as wanted.
        std::optional<FC::Target> WaitFor(FollowResort& resort, const std::function<bool(const Guests::Guest&)>& wanted, const u32 frames = 3'000)
        {
            for (u32 i = 0; i < frames; ++i)
            {
                if (auto found = FindDrawnGuest(*resort.Valley, wanted))
                    return found;
                resort.Frame();
            }
            return std::nullopt;
        }
    } // namespace

    // The heart of it, in one guest's morning: they are in the picture wherever they are drawn, nothing is in
    // the way, and the camera neither loses them nor lets go.
    TEST(KestrelFollowCamera, ItStaysWithAGuestInTheQueueOnTheLiftDownTheRunAndAtTheDoor)
    {
        FollowResort resort;
        auto& scene = *resort.Valley;
        resort.SetSpeed(1);
        resort.Frame();
        resort.MakeHungry();
        bool queued = false, rode = false, skied = false, inside = false, cameOut = false, sat = false;
        for (u32 tries = 0; tries < 6 && !(queued && rode && skied && inside && cameOut && sat); ++tries)
        {
            const auto chosen = WaitFor(resort, [&](const Guests::Guest& guest)
                                        {
                                            const bool sits = tries == 0 || sat;
                                            const auto* ride = RideOf(scene, { FC::Kind::Person, 0, guest.Id & ~Lifts::kGuestRiderBit });
                                            return guest.Leaving == Guests::Departure::None && (sits ? IsSkiing(guest) && guest.Id % 7 == tries : ride && ride->Seated); });
            if (!chosen)
                continue;
            ASSERT_TRUE(FC::Start(scene, *chosen));
            for (u32 i = 0; i < 6'000 && FC::Followed(scene).What != FC::Kind::Nobody; ++i)
            {
                resort.Frame();
                if (FC::Followed(scene).What == FC::Kind::Nobody)
                    break;
                ASSERT_EQ(FC::Followed(scene), *chosen);
                const auto* member = DrawnMember(scene, chosen->Id);
                const auto* guest = GuestCrowd::GuestShown(scene, Lifts::kGuestRiderBit | chosen->Id);
                const bool away = !member;
                cameOut |= inside && !away;
                inside |= away && guest && guest->Act == Guests::Activity::Resting;
                ExpectClear(scene, Shown(scene).Position, std::format("guest {} frame {}", chosen->Id, i));
                if (::testing::Test::HasFailure())
                    return;
                if (away || i < 120)
                    continue;
                const auto* ride = RideOf(scene, *chosen);
                rode |= ride != nullptr;
                sat |= ride && ride->Seated;
                skied |= guest && IsSkiing(*guest);
                queued |= guest && guest->Act == Guests::Activity::WithLift && !ride;
                const auto& shown = Shown(scene);
                const std::string when = std::format("guest {} frame {}", chosen->Id, i);
                const glm::vec3 at = scene.RebasedToAbsolute(glm::vec3(member->Transform[3])) + glm::vec3(0.0f, 1.0f, 0.0f);
                const f32 off = std::acos(std::clamp(glm::dot(shown.Orientation * glm::vec3(0.0f, 0.0f, -1.0f), glm::normalize(at - shown.Position)), -1.0f, 1.0f));
                // With a house or a tree right behind them the camera is over their head and looks down.
                const f32 metres = glm::distance(at, shown.Position);
                EXPECT_LT(off, metres < 4.0f ? 0.6f : 0.39f) << when << ": out of the picture, seen from " << metres << " m";
                ExpectClear(scene, shown.Position, when);
                if (::testing::Test::HasFailure())
                    return;
            }
        }
        EXPECT_TRUE(queued);
        EXPECT_TRUE(rode);
        EXPECT_TRUE(sat) << "in the chair";
        EXPECT_TRUE(skied);
        EXPECT_TRUE(inside) << "and waited at the restaurant";
        EXPECT_TRUE(cameOut) << "until they came out again";
    }

    TEST(KestrelFollowCamera, TheGameTheDigestAndASaveKnowNothingOfIt)
    {
        FollowResort resort, twin;
        const auto both = [&](const u32 frames)
        {
            for (u32 i = 0; i < frames; ++i)
            {
                resort.Frame();
                twin.Frame();
            }
        };
        both(2);
        const auto guest = FindDrawnGuest(*resort.Valley, IsSkiing);
        ASSERT_TRUE(guest);
        const auto before = StateDigest::Compute(*resort.Valley);
        ASSERT_EQ(before, StateDigest::Compute(*twin.Valley));
        ASSERT_TRUE(FC::Start(*resort.Valley, *guest));
        for (const u32 speed : { 1u, 0u, 3u, Clock::kWatchSpeed, 5u })
        {
            SCOPED_TRACE(speed);
            resort.SetSpeed(speed);
            twin.SetSpeed(speed);
            FC::Show(*resort.Valley, speed % 2 == 0 ? View::Eyes : View::Behind);
            both(60);
            EXPECT_EQ(StateDigest::Compute(*resort.Valley), StateDigest::Compute(*twin.Valley));
            EXPECT_EQ(SaveGameSerializer::CaptureSceneState(*resort.Valley), SaveGameSerializer::CaptureSceneState(*twin.Valley)) << "not even the camera's place";
            if (speed == 1)
                EXPECT_EQ(FC::Followed(*resort.Valley), *guest) << "the control: it does follow";
        }
        EXPECT_NE(StateDigest::Compute(*resort.Valley), before) << "the control: the game went on";
        FC::Stop(*resort.Valley);
        both(60);
        EXPECT_EQ(StateDigest::Compute(*resort.Valley), StateDigest::Compute(*twin.Valley));
    }

    // Turning and the wheel are the view's own; any other movement of the camera ends it, where it is.
    TEST(KestrelFollowCamera, ThePlayerTurnsAndZoomsItAndMovingTheCameraEndsIt)
    {
        FollowResort resort;
        auto& scene = *resort.Valley;
        resort.SetSpeed(0);
        resort.Frame();
        const auto guest = FindDrawnGuest(scene, IsSkiing);
        ASSERT_TRUE(guest);
        struct Rested
        {
            Rested()
            {
                SyntheticInput::Reset();
            }
            ~Rested()
            {
                SyntheticInput::Reset();
                Input::Update();
                Input::DiscardPendingKeyPresses();
            }
        } rested;
        const auto point = [](const f32 x)
        { SyntheticInput::SetMousePosition({ x, 540.0f }); };
        const auto play = [&](const u32 frames)
        {
            for (u32 i = 0; i < frames; ++i)
            {
                // As the scripts say while no panel is under the pointer.
                resort.Camera().Allow(true, true, true);
                Input::Update();
                resort.Frame();
            }
        };
        const auto follows = [&]
        { return FC::Followed(scene) == *guest; };
        point(960.0f);
        play(2);
        const glm::vec3 stood = GameEye(scene);
        ASSERT_TRUE(FC::Start(scene, *guest));
        play(180);
        ASSERT_TRUE(follows());
        EXPECT_LT(glm::distance(GameEye(scene), stood), 0.01f) << "the game's own camera waits";

        // The pointer lies at the edge, as it does when a player lets go of the mouse.
        point(1'919.0f);
        play(60);
        EXPECT_TRUE(follows());
        point(960.0f);
        play(60);

        const auto before = Shown(scene);
        Input::OnMouseScrolled(0.0f, -4.0f);
        play(120);
        EXPECT_TRUE(follows());
        EXPECT_GT(glm::distance(Shown(scene).Position, before.Position), 1.0f) << "further away";
        SyntheticInput::SetMouseButton(Mouse::ButtonRight, true);
        play(1);
        point(1'360.0f);
        play(30);
        EXPECT_TRUE(follows());
        EXPECT_LT(std::abs(glm::dot(Shown(scene).Orientation, before.Orientation)), 0.99f) << "turned";
        SyntheticInput::SetMouseButton(Mouse::ButtonRight, false);
        point(960.0f);
        play(2);

        for (const KeyCode key : { Key::W, Key::E, Key::PageDown })
        {
            SCOPED_TRACE(static_cast<i32>(key));
            ASSERT_TRUE(FC::Start(scene, *guest));
            play(120);
            const glm::vec3 shown = Shown(scene).Position;
            SyntheticInput::SetKey(key, true);
            play(1);
            SyntheticInput::SetKey(key, false);
            EXPECT_EQ(FC::Followed(scene).What, FC::Kind::Nobody);
            EXPECT_FALSE(resort.Camera().IsLent());
            EXPECT_LT(glm::distance(Shown(scene).Position, shown), 2.0f) << "no jump";
            play(60);
            EXPECT_EQ(scene.GetPresentationOverride(), nullptr) << "the game's own view again";
            EXPECT_LT(glm::distance(GameEye(scene), shown), 30.0f) << "and it is there, not where it was before";
            const glm::vec3 at = scene.RebasedToAbsolute(glm::vec3(DrawnMember(scene, guest->Id)->Transform[3]));
            const glm::vec3 ahead = -glm::vec3(scene.ComputeWorldTransform(scene.GetPrimaryCameraEntity())[2]);
            EXPECT_GT(glm::dot(glm::normalize(ahead), glm::normalize(at - GameEye(scene))), std::cos(0.3f)) << "they are still in the picture";
        }
    }

    TEST(KestrelFollowCamera, ItEndsWhenTheyGoHomeAndWhenWhatItFollowsIsTakenAway)
    {
        FollowResort resort;
        auto& scene = *resort.Valley;
        resort.SetSpeed(1);
        resort.Frame();

        // A chair, until its lift is gone.
        const auto* lifts = GuestCrowd::LiftFrame(scene);
        ASSERT_NE(lifts, nullptr);
        ASSERT_TRUE(lifts->Lines.contains(resort.Chair));
        ASSERT_GT(lifts->Lines.at(resort.Chair).Grips.Num(), 3);
        const FC::Target chair{ FC::Kind::Carrier, 2, resort.Chair };
        EXPECT_TRUE(FC::Describe(scene, chair).starts_with("Chair\n")) << FC::Describe(scene, chair);
        ASSERT_TRUE(FC::Start(scene, chair));
        for (u32 i = 0; i < 1'200; ++i)
        {
            resort.Frame();
            ASSERT_EQ(FC::Followed(scene), chair);
            if (i > 120)
                ExpectClear(scene, Shown(scene).Position, std::format("chair, frame {}", i));
        }
        const glm::vec3 last = Shown(scene).Position;
        auto& site = *const_cast<KestrelConstructionComponent*>(Construction::Find(scene));
        std::ranges::find(site.Records, resort.Chair, &Construction::Record::Id)->Present = false;
        ++site.Revision;
        for (u32 i = 0; i < 60; ++i)
            resort.Frame();
        EXPECT_EQ(FC::Followed(scene).What, FC::Kind::Nobody);
        EXPECT_TRUE(FC::Describe(scene, chair).empty());
        EXPECT_EQ(scene.GetPresentationOverride(), nullptr);
        EXPECT_LT(glm::distance(GameEye(scene), last), 60.0f) << "the camera stays there";
        EXPECT_FALSE(FC::Start(scene, chair)) << "nobody to follow";

        // A guest, until the coach has taken them over the edge of the map.
        resort.SetSpeed(0);
        resort.Frame();
        const auto guest = FindDrawnGuest(scene, IsSkiing);
        ASSERT_TRUE(guest);
        ASSERT_TRUE(FC::Start(scene, *guest));
        resort.SetSpeed(4);
        for (u32 i = 0; i < 6'000 && FC::Followed(scene).What != FC::Kind::Nobody; ++i)
            resort.Frame();
        EXPECT_EQ(FC::Followed(scene).What, FC::Kind::Nobody);
        EXPECT_FALSE(resort.Camera().IsLent()) << "the player has the camera again";
    }

    TEST(KestrelFollowCamera, AMessageALoadedGameAndPictureModeTakeTheCamera)
    {
        FollowResort resort;
        auto& scene = *resort.Valley;
        resort.SetSpeed(0);
        resort.Frame();
        const auto guest = FindDrawnGuest(scene, IsSkiing);
        ASSERT_TRUE(guest);
        const auto follow = [&]
        {
            ASSERT_TRUE(FC::Start(scene, *guest));
            for (u32 i = 0; i < 180; ++i)
                resort.Frame();
            ASSERT_EQ(FC::Followed(scene), *guest);
        };
        // Clicked while it follows: the camera goes to what the message is about.
        ASSERT_NO_FATAL_FAILURE(follow());
        resort.LookAtTheBase();
        resort.Frame();
        EXPECT_EQ(FC::Followed(scene).What, FC::Kind::Nobody);
        EXPECT_EQ(scene.GetPresentationOverride(), nullptr);

        // Picture mode begins from what the player saw, and gives the same back.
        ASSERT_NO_FATAL_FAILURE(follow());
        const auto shown = Shown(scene);
        const auto root = FreshTempDir("FollowPicture");
        Picture::Mode mode;
        ASSERT_TRUE(mode.Enter(scene, { root / "Pictures", root / "PictureMode.json" }));
        EXPECT_EQ(FC::Followed(scene).What, FC::Kind::Nobody);
        EXPECT_LT(glm::distance(Shown(scene).Position, shown.Position), 0.5f);
        EXPECT_FALSE(FC::Start(scene, *guest)) << "picture mode has the camera";
        mode.Leave();
        // Also from the way back to the player's camera.
        ASSERT_NO_FATAL_FAILURE(follow());
        FC::Stop(scene);
        for (u32 i = 0; i < 6; ++i)
            resort.Frame();
        ASSERT_NE(scene.GetPresentationOverride(), nullptr) << "control: on the way back";
        const glm::vec3 between = Shown(scene).Position;
        ASSERT_GT(glm::distance(between, GameEye(scene)), 2.0f) << "control";
        ASSERT_TRUE(mode.Enter(scene, { root / "Pictures", root / "PictureMode.json" }));
        EXPECT_LT(glm::distance(Shown(scene).Position, between), 0.5f);
        mode.Leave();
        for (u32 i = 0; i < 5; ++i)
            resort.Frame();
        EXPECT_EQ(scene.GetPresentationOverride(), nullptr);

        // Another game: nothing of the first is left in it.
        ASSERT_NO_FATAL_FAILURE(follow());
        FollowResort other;
        other.Frame();
        EXPECT_EQ(FC::Followed(*other.Valley).What, FC::Kind::Nobody);
        EXPECT_EQ(other.Valley->GetPresentationOverride(), nullptr);
        EXPECT_FALSE(other.Camera().IsLent());
    }

    // Each scene has its own, and one that goes takes its own with it.
    TEST(KestrelFollowCamera, TwoScenesDoNotTakeTheCameraFromEachOther)
    {
        FollowResort first;
        first.SetSpeed(0);
        first.Frame();
        const auto guest = FindDrawnGuest(*first.Valley, IsSkiing);
        ASSERT_TRUE(guest);
        ASSERT_TRUE(FC::Start(*first.Valley, *guest));
        {
            FollowResort second;
            second.SetSpeed(0);
            second.Frame();
            ASSERT_TRUE(FC::Start(*second.Valley, *guest));
            EXPECT_EQ(FC::Followed(*first.Valley), *guest);
            EXPECT_EQ(FC::Followed(*second.Valley), *guest);
            // Another game begins: the old one's camera is given back before its scene goes.
            FC::CutAllBut(second.Valley.get());
            EXPECT_EQ(FC::Followed(*second.Valley), *guest);
        }
        EXPECT_EQ(FC::Followed(*first.Valley).What, FC::Kind::Nobody);
        EXPECT_FALSE(first.Camera().IsLent());
        EXPECT_EQ(first.Valley->GetPresentationOverride(), nullptr);
    }

    TEST(KestrelFollowCamera, SomebodyAtWorkHasGoneWithTheirLiftAndWithTheCrew)
    {
        FollowResort resort;
        auto& scene = *resort.Valley;
        resort.Apply(Patrol::kSetPatrolCommand, Patrol::SetPatrolCommand{ 0, 3, 0, 0 });
        resort.SetSpeed(1);
        const auto drawn = [&](const auto& wanted) -> std::optional<FC::Target>
        {
            for (const auto& body : GuestCrowd::Members(scene))
                for (const auto& member : body)
                    if (wanted(member.StableID))
                        return FC::Target{ FC::Kind::Person, 0, member.StableID };
            return std::nullopt;
        };
        const auto findPatroller = [&]
        { return drawn([](const u64 id)
                       { return (id & GuestCrowd::kRescuerMember) == GuestCrowd::kPatrolMember; }); };
        for (u32 i = 0; i < 3'000 && !findPatroller(); ++i)
            resort.Frame();
        const auto patroller = findPatroller();
        ASSERT_TRUE(patroller) << "nobody is on patrol";
        resort.SetSpeed(0);
        resort.Frame();
        ASSERT_TRUE(FC::Start(scene, *patroller));
        for (u32 i = 0; i < 60; ++i)
            resort.Frame();
        const auto known = FC::Followed(scene);
        ASSERT_EQ(known.Id, patroller->Id);
        auto& patrol = *const_cast<KestrelPatrolComponent*>(Patrol::Find(std::as_const(scene)));
        const auto place = static_cast<i32>(known.Id & ~GuestCrowd::kPatrolMember);
        // Somebody more is hired: nothing changes for the one followed.
        const i32 crew = patrol.Crew.Num();
        resort.Apply(Patrol::kSetPatrolCommand, Patrol::SetPatrolCommand{ 0, static_cast<u32>(crew) + 1, 0, 0 });
        resort.SetSpeed(1);
        for (u32 i = 0; i < 3'000 && patrol.Crew.Num() == crew; ++i)
            resort.Frame();
        resort.SetSpeed(0);
        for (u32 i = 0; i < 60; ++i)
            resort.Frame();
        ASSERT_EQ(patrol.Crew.Num(), crew + 1) << "control: one more";
        EXPECT_EQ(FC::Followed(scene).Id, known.Id) << "one more does not end it";
        // That one goes home, and the next moves up to the same place.
        patrol.Crew.RemoveAt(place);
        patrol.CrewNumbers.RemoveAt(place);
        ASSERT_TRUE(patrol.Crew.IsValidIndex(place));
        for (u32 i = 0; i < 60; ++i)
            resort.Frame();
        EXPECT_EQ(FC::Followed(scene).What, FC::Kind::Nobody);
        EXPECT_TRUE(FC::Describe(scene, known).empty()) << "and its card goes";

        // The attendant of a lift that is taken away while the clock stands.
        const auto attendant = drawn([](const u64 id)
                                     { return (id & GuestCrowd::kRescuerMember) == GuestCrowd::kAttendantIds; });
        ASSERT_TRUE(attendant);
        ASSERT_FALSE(FC::Describe(scene, *attendant).empty());
        ASSERT_TRUE(FC::Start(scene, *attendant));
        resort.Frame();
        auto& lifts = *const_cast<KestrelLiftsComponent*>(Lifts::Find(std::as_const(scene)));
        for (i32 i = lifts.Operated.Num() - 1; i >= 0; --i)
        {
            if ((lifts.Operated[i].Id & GuestCrowd::kStaffSerial) != (attendant->Id & GuestCrowd::kStaffSerial))
                continue;
            auto& site = *const_cast<KestrelConstructionComponent*>(Construction::Find(scene));
            std::ranges::find(site.Records, lifts.Operated[i].ConstructionObject, &Construction::Record::Id)->Present = false;
            ++site.Revision;
            lifts.Operated.RemoveAt(i);
            ++lifts.Revision;
        }
        for (u32 i = 0; i < 60; ++i)
            resort.Frame();
        EXPECT_TRUE(FC::Describe(scene, *attendant).empty());
        EXPECT_EQ(FC::Followed(scene).What, FC::Kind::Nobody);
    }

    // A house stands where the player's camera would come back to.
    TEST(KestrelFollowCamera, ThePlayersCameraComesBackOutsideAHouse)
    {
        FollowResort resort;
        auto& scene = *resort.Valley;
        resort.SetSpeed(0);
        resort.Frame();
        const auto guest = FindDrawnGuest(scene, IsSkiing);
        ASSERT_TRUE(guest);
        const auto endsAt = [&](const std::optional<Construction::Record>& house)
        {
            EXPECT_TRUE(FC::Start(scene, *guest));
            for (u32 i = 0; i < 180; ++i)
                resort.Frame();
            auto& records = const_cast<KestrelConstructionComponent*>(Construction::Find(std::as_const(scene)))->Records;
            if (house)
                records.Add(*house);
            FC::Stop(scene);
            if (house)
                records.RemoveAt(records.Num() - 1); // only the way back has it to mind
            for (u32 i = 0; i < 60; ++i)
                resort.Frame();
            return GameEye(scene);
        };
        const glm::vec3 open = endsAt(std::nullopt);
        Construction::Record house;
        house.Kind = Construction::Kind::Building;
        house.Center = open;
        house.Size = glm::vec3(8.0f);
        const glm::vec3 off = glm::abs(endsAt(house) - open);
        EXPECT_GT(std::max({ off.x, off.y, off.z }), 4.0f) << "inside the house";
    }

    // On the way to them the camera still looks somewhere else. Ended there, it stays there.
    TEST(KestrelFollowCamera, EndedOnTheWayToThemItStaysWhereItIs)
    {
        FollowResort resort;
        auto& scene = *resort.Valley;
        resort.SetSpeed(0);
        resort.Frame();
        const auto guest = FindDrawnGuest(scene, IsSkiing);
        ASSERT_TRUE(guest);
        ASSERT_TRUE(FC::Start(scene, *guest));
        for (u32 i = 0; i < 9; ++i)
            resort.Frame();
        const auto shown = Shown(scene);
        ASSERT_GT(glm::distance(shown.Position, scene.RebasedToAbsolute(glm::vec3(DrawnMember(scene, guest->Id)->Transform[3]))), 60.0f) << "control: on the way";
        FC::Stop(scene);
        for (u32 i = 0; i < 60; ++i)
            resort.Frame();
        EXPECT_LT(glm::distance(GameEye(scene), shown.Position), 15.0f);
    }

    // F10 (#2347) before it, during it and after it.
    TEST(KestrelFollowCamera, TheInterfaceHidesAndComesBackWhileItFollows)
    {
        FollowResort resort;
        auto& scene = *resort.Valley;
        resort.SetSpeed(0);
        resort.Frame();
        const auto guest = FindDrawnGuest(scene, IsSkiing);
        ASSERT_TRUE(guest);
        const auto play = [&]
        {
            for (u32 i = 0; i < 120; ++i)
                resort.Frame();
        };
        HiddenInterface hidden;
        ASSERT_TRUE(FC::Start(scene, *guest));
        play();
        const glm::vec3 from = Shown(scene).Position;
        EXPECT_FALSE(Shown(scene).HideUI);
        ASSERT_TRUE(hidden.Hide(scene));
        play();
        EXPECT_TRUE(Shown(scene).HideUI);
        EXPECT_GT(Shown(scene).HiddenEntities.Num(), 0) << "the working marks go too";
        EXPECT_LT(glm::distance(Shown(scene).Position, from), 0.05f);
        hidden.Show();
        EXPECT_FALSE(Shown(scene).HideUI);
        EXPECT_EQ(Shown(scene).HiddenEntities.Num(), 0);
        play();
        EXPECT_EQ(FC::Followed(scene), *guest);

        // It ends while nothing is shown over the mountain: that stays so.
        ASSERT_TRUE(hidden.Hide(scene));
        FC::Stop(scene);
        play();
        EXPECT_TRUE(Shown(scene).HideUI);
        EXPECT_FALSE(Shown(scene).OwnView) << "the game's own camera";
        // And it can begin there.
        ASSERT_TRUE(FC::Start(scene, *guest));
        play();
        EXPECT_TRUE(Shown(scene).HideUI && Shown(scene).OwnView);
        FC::Stop(scene);
        play();
        hidden.Show();
        EXPECT_EQ(scene.GetPresentationOverride(), nullptr);
    }

    // What is drawn by distance, and heard, is drawn and heard for whoever looks.
    TEST(KestrelFollowCamera, TheEarIsWhereTheEyeIs)
    {
        FollowResort resort;
        auto& scene = *resort.Valley;
        resort.SetSpeed(0);
        resort.Frame();
        const auto guest = FindDrawnGuest(scene, IsSkiing);
        ASSERT_TRUE(guest);
        ASSERT_TRUE(FC::Start(scene, *guest));
        for (u32 i = 0; i < 120; ++i)
            resort.Frame();
        const auto ear = ResortSound::CameraListener(scene);
        ASSERT_TRUE(ear);
        EXPECT_LT(glm::distance(ear->Position, Shown(scene).Position), 0.01f);
        EXPECT_GT(glm::dot(ear->Forward, Shown(scene).Orientation * glm::vec3(0.0f, 0.0f, -1.0f)), 0.999f);
        FC::Stop(scene);
        for (u32 i = 0; i < 60; ++i)
            resort.Frame();
        EXPECT_LT(glm::distance(ResortSound::CameraListener(scene)->Position, GameEye(scene)), 0.01f);
    }

    TEST(KestrelFollowCamera, TheRayFindsPeopleCoachesAndChairs)
    {
        FollowResort resort;
        auto& scene = *resort.Valley;
        resort.SetSpeed(1);
        resort.Frame();
        const auto look = [&](const glm::vec3& at)
        {
            const glm::vec3 from = at + glm::vec3(18.0f, 30.0f, 12.0f);
            return FC::Along(scene, from, glm::normalize(at - from), 200.0f);
        };
        const auto guest = FindDrawnGuest(scene, IsSkiing);
        ASSERT_TRUE(guest);
        const auto* member = DrawnMember(scene, guest->Id);
        EXPECT_EQ(look(scene.RebasedToAbsolute(glm::vec3(member->Transform[3])) + glm::vec3(0.0f, 1.0f, 0.0f)), *guest);
        const auto& line = GuestCrowd::LiftFrame(scene)->Lines.at(resort.Chair);
        std::optional<FC::Target> chair;
        for (i32 grip = 0; grip < line.Grips.Num() && !(chair && chair->What == FC::Kind::Carrier); ++grip)
            chair = look(glm::vec3(line.Grips[grip][3]) - glm::vec3(0.0f, 1.5f, 0.0f));
        ASSERT_TRUE(chair);
        EXPECT_EQ(chair->What, FC::Kind::Carrier);
        EXPECT_EQ(chair->Id, resort.Chair);
        bool coach = false;
        for (u32 i = 0; i < 6'000 && !coach; ++i)
        {
            resort.Frame();
            for (const auto& each : GuestCrowd::Coaches(scene))
            {
                if (each.Hidden)
                    continue;
                const FC::Target target{ FC::Kind::Coach, each.Index, each.Run };
                EXPECT_TRUE(FC::Describe(scene, target).starts_with("Coach\n"));
                EXPECT_TRUE(FC::Start(scene, target));
                coach = true;
                break;
            }
        }
        EXPECT_TRUE(coach) << "a coach came";
        for (u32 i = 0; i < 120 && FC::Followed(scene).What == FC::Kind::Coach; ++i)
            resort.Frame();
        FC::Cut(scene);
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    // The card and its key in the real HUD; no GPU.
    TEST(KestrelFollowCard, TheKeyFollowsWhoeverIsChosenThenChangesTheViewAndEscLetsGo)
    {
        ASSERT_TRUE(StartScriptRuntimeOnce());
        std::ifstream fixture(ProjectDirectory() / "Fixtures" / "cp2-first-business.json"), season(ProjectDirectory() / "Fixtures" / "cp2-first-business-season.json");
        auto scene = PrepareGameFixtureScene(nlohmann::json::parse(fixture), nlohmann::json::parse(season).at("configurations").at(0), 42);
        ResetWaterSystems();
        scene->OnViewportResize(1280, 720);
        SceneSession session(*scene);
        World::OpenResort(*scene);
        struct Rested
        {
            ~Rested()
            {
                SyntheticInput::Reset();
                Input::DiscardPendingKeyPresses();
            }
        } rested;
        const auto play = [&](const u32 frames)
        {
            for (u32 i = 0; i < frames; ++i)
            {
                scene->OnUpdateRuntimeFixed(Timestep{ kFrame }, kFrame);
                GuestCrowd::Present(*scene, kFrame, false);
                FC::PresentFrame(*scene, kFrame);
            }
        };
        const auto press = [&](const KeyCode key)
        {
            SyntheticInput::SetKey(key, true);
            Input::OnKeyAction(key, true);
            play(2);
            SyntheticInput::SetKey(key, false);
            Input::OnKeyAction(key, false);
            play(2);
        };
        std::optional<FC::Target> guest;
        for (u32 i = 0; i < 400 && !guest; ++i)
        {
            play(1);
            guest = FindDrawnGuest(*scene, [](const Guests::Guest& each)
                                   { return each.Act == Guests::Activity::Skiing || each.Act == Guests::Activity::Deciding || each.Act == Guests::Activity::WithLift; });
        }
        ASSERT_TRUE(guest) << "nobody came";
        ASSERT_TRUE(scene->GetGameState().Commands.Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 }).Accepted);
        play(4);
        if (!DrawnMember(*scene, guest->Id))
            guest = FindDrawnGuest(*scene, [](const Guests::Guest&)
                                   { return true; });
        ASSERT_TRUE(guest);
        // As a click on them does: where the pointer is on the mountain is known only to a drawn picture
        // (KestrelFollowVisualEvidenceTest clicks).
        ScriptClass checks("Kestrel.UI", "ThemeChecks");
        MonoMethod* choose = checks.GetMethod("ChooseSomebody", 3);
        ASSERT_NE(choose, nullptr);
        const auto chooseGuest = [&]
        {
            u32 kind = static_cast<u32>(guest->What);
            void* arguments[3] = { &kind, &guest->Place, &guest->Id };
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, choose, arguments, &threw);
            EXPECT_FALSE(threw);
            play(4);
        };
        const auto shown = [&]
        { return scene->FindEntityByName("Follow Card").GetComponent<UIRectTransformComponent>().m_AnchoredPosition.x < 50'000.0f; };
        EXPECT_FALSE(shown());
        press(Key::C);
        EXPECT_EQ(FC::Followed(*scene).What, FC::Kind::Nobody) << "nobody is chosen";
        chooseGuest();
        EXPECT_TRUE(shown());
        EXPECT_EQ(FC::Followed(*scene).What, FC::Kind::Nobody) << "the card alone moves nothing";
        press(Key::C);
        ASSERT_EQ(FC::Followed(*scene), *guest);
        EXPECT_TRUE(shown());
        EXPECT_NE(scene->FindEntityByName("Follow Words").GetComponent<UITextComponent>().m_Text.find("Guest"), std::string::npos);
        EXPECT_EQ(FC::Shown(*scene), View::Behind);
        press(Key::C);
        EXPECT_EQ(FC::Shown(*scene), View::Eyes);
        press(Key::C);
        EXPECT_EQ(FC::Shown(*scene), View::Behind);
        play(60);
        press(Key::Escape);
        EXPECT_EQ(FC::Followed(*scene).What, FC::Kind::Nobody);
        EXPECT_FALSE(shown());
        play(60);
        EXPECT_EQ(scene->GetPresentationOverride(), nullptr);

        // With a tool in hand the key does nothing.
        chooseGuest();
        EXPECT_TRUE(shown());
        {
            MonoMethod* plan = checks.GetMethod("PlanHut", 4);
            ASSERT_NE(plan, nullptr);
            const glm::vec3 place = scene->RebasedToAbsolute(glm::vec3(DrawnMember(*scene, guest->Id)->Transform[3]));
            f32 x = place.x + 40.0f, y = place.y, z = place.z, metres = 200.0f;
            void* arguments[4] = { &x, &y, &z, &metres };
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, plan, arguments, &threw);
            ASSERT_FALSE(threw);
            play(4);
        }
        press(Key::C);
        EXPECT_EQ(FC::Followed(*scene).What, FC::Kind::Nobody) << "a tool is in hand";
        press(Key::Escape);
        chooseGuest();
        press(Key::C);
        EXPECT_EQ(FC::Followed(*scene), *guest) << "the control: put away, it follows again";
        press(Key::Escape);
        play(60);

        // Esc puts the card away as well.
        chooseGuest();
        EXPECT_TRUE(shown());
        press(Key::Escape);
        EXPECT_FALSE(shown());
        FC::Cut(*scene);
    }
#endif
} // namespace Kestrel::Tests
