// OLO_TEST_LAYER: unit
// Precipitation goes down the picture whatever the camera's tilt and movement (PrecipitationView.h, #2281).

#include "OloEnginePCH.h"

#include "OloEngine/Precipitation/PrecipitationEmitter.h"
#include "OloEngine/Precipitation/PrecipitationView.h"
#include "OloEngine/Renderer/PostProcessSettings.h"

#include <gtest/gtest.h>
#include <glm/gtc/matrix_transform.hpp>

#include <limits>

using namespace OloEngine;

namespace
{
    constexpr f32 kFov = glm::radians(45.0f);
    constexpr f32 kFrame = 1.0f / 30.0f;

    PrecipitationView Look(const glm::vec3& at, f32 tiltDegrees, f32 yawDegrees = 0.0f, f32 fov = kFov)
    {
        const glm::mat4 camera = glm::translate(glm::mat4(1.0f), at) *
                                 glm::mat4_cast(glm::quat(glm::vec3(glm::radians(-tiltDegrees), glm::radians(yawDegrees), 0.0f)));
        return PrecipitationView::FromMatrices(at, glm::inverse(camera), glm::perspective(fov, 16.0f / 9.0f, 0.1f, 1000.0f));
    }

    // Half heights from the middle of the picture, y up.
    glm::vec2 OnScreen(const PrecipitationView& view, const glm::vec3& at)
    {
        const glm::vec3 from = at - view.Position;
        return glm::vec2(glm::dot(from, view.Right), glm::dot(from, view.Up)) / (glm::dot(from, view.Forward) * view.TanHalfFov);
    }

    // Places all over the picture, near and far.
    std::vector<glm::vec3> InThePicture(const PrecipitationView& view)
    {
        std::vector<glm::vec3> places;
        for (const f32 depth : { 2.0f, 15.0f, 60.0f })
            for (f32 x = -1.7f; x <= 1.7f; x += 0.34f)
                for (f32 y = -1.0f; y <= 1.0f; y += 0.25f)
                    places.push_back(view.Position + depth * (view.Forward + view.TanHalfFov * (x * view.Right + y * view.Up)));
        return places;
    }

    f32 HighestRise(const PrecipitationView& before, const PrecipitationView& now, const glm::vec3& velocity, const PrecipitationCarry* carry)
    {
        f32 rise = -1.0f;
        for (const glm::vec3& at : InThePicture(before))
        {
            const glm::vec3 then = (carry ? carry->Apply(at) : at) + velocity * kFrame;
            if (glm::dot(then - now.Position, now.Forward) > 0.5f)
                rise = std::max(rise, OnScreen(now, then).y - OnScreen(before, at).y);
        }
        return rise;
    }
} // namespace

TEST(PrecipitationView, ReadsACameraOfEitherBackend)
{
    auto projection = glm::perspective(kFov, 2.0f, 0.1f, 1000.0f);
    const glm::mat4 view = glm::lookAt(glm::vec3(1.0f, 2.0f, 3.0f), glm::vec3(1.0f, 2.0f, -5.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    for (int backend = 0; backend < 2; ++backend)
    {
        const auto seen = PrecipitationView::FromMatrices(glm::vec3(1.0f, 2.0f, 3.0f), view, projection);
        EXPECT_NEAR(glm::distance(seen.Forward, glm::vec3(0.0f, 0.0f, -1.0f)), 0.0f, 1e-5f);
        EXPECT_NEAR(glm::distance(seen.Up, glm::vec3(0.0f, 1.0f, 0.0f)), 0.0f, 1e-5f);
        EXPECT_NEAR(seen.TanHalfFov, std::tan(0.5f * kFov), 1e-5f);
        projection[1][1] = -projection[1][1];
    }
    EXPECT_EQ(PrecipitationView::FromMatrices({}, view, glm::ortho(-1.0f, 1.0f, -1.0f, 1.0f)).TanHalfFov, 0.0f);
}

TEST(PrecipitationView, NoFlakeClimbsTheScreenAtAnyTiltInAnyWind)
{
    auto settings = PrecipitationSettings::GetDefaultsForType(PrecipitationType::Snow);
    settings.WindDriftLimit = 1.5f;
    u32 climbedBefore = 0;
    for (f32 tilt = -80.0f; tilt <= 89.0f; tilt += 6.5f)
    {
        const auto view = Look({ 100.0f, 700.0f, -50.0f }, tilt, 33.0f);
        for (f32 blowsTo = 0.0f; blowsTo < 360.0f; blowsTo += 30.0f)
        {
            const glm::vec3 wind(std::cos(glm::radians(blowsTo)), 0.0f, std::sin(glm::radians(blowsTo)));
            const glm::vec3 blown = PrecipitationEmitter::SteadyVelocity(settings, wind, 21.0f);
            climbedBefore += HighestRise(view, view, blown, nullptr) > 0.0f ? 1u : 0u;
            const glm::vec3 kept = KeepFallingOnScreen(blown, view.LowerEdge(), view.UpperEdge());
            EXPECT_LT(HighestRise(view, view, kept, nullptr), 0.0f) << "tilt " << tilt << " wind to " << blowsTo;
            EXPECT_FLOAT_EQ(kept.y, blown.y) << "it falls as fast";
            EXPECT_LT(glm::length(glm::vec2(kept.x, kept.z)), -kept.y) << "and is no blizzard from the front";
            if (tilt > 20.0f && tilt < 45.0f)
            {
                EXPECT_LT(glm::distance(kept, blown), 0.05f) << "at the usual tilts the drift is as it was";
            }
        }
    }
    EXPECT_GT(climbedBefore, 20u) << "control: blown as it is, it climbs in the steep views";
}

TEST(PrecipitationView, NoMovementOfTheCameraSendsAFlakeUpTheScreen)
{
    const glm::vec3 eye(100.0f, 700.0f, -50.0f);
    for (const f32 tilt : { 26.0f, 47.0f, 62.0f, 78.0f, 85.0f })
    {
        const auto before = Look(eye, tilt);
        const glm::vec3 falling = KeepFallingOnScreen({ 0.0f, -6.0f, 0.0f }, before.LowerEdge(), before.UpperEdge());
        for (const glm::vec3& way : { glm::vec3(0.0f, 0.0f, 9.0f), glm::vec3(0.0f, 0.0f, -9.0f), glm::vec3(9.0f, 0.0f, 0.0f), glm::vec3(0.0f, -4.0f, 0.0f),
                                      -9.0f * before.Forward, 9.0f * before.Forward, glm::vec3(0.0f, 0.0f, 0.05f), glm::vec3(0.0f, -0.05f, 0.0f) })
        {
            const auto now = Look(eye + way, tilt);
            const auto carry = CarryWithCamera(before, now, kFrame);
            EXPECT_LE(HighestRise(before, now, glm::vec3(0.0f), &carry), 1e-4f) << "hanging in a pause, tilt " << tilt << ", camera by " << way.x << ' ' << way.y << ' ' << way.z;
            EXPECT_LT(HighestRise(before, now, falling, &carry), 0.0f) << "tilt " << tilt << ", camera by " << way.x << ' ' << way.y << ' ' << way.z;
        }
        // Pulled back like the player pulls it, a flake in the world shoots up.
        EXPECT_GT(HighestRise(before, Look(eye + glm::vec3(0.0f, 0.0f, 9.0f), tilt), falling, nullptr), 0.1f) << "control";

        for (const f32 tilts : { 3.0f, -3.0f })
        {
            const auto now = Look(eye, tilt + tilts);
            const auto carry = CarryWithCamera(before, now, kFrame);
            EXPECT_LE(HighestRise(before, now, glm::vec3(0.0f), &carry), 1e-4f) << "tilting by " << tilts << " from " << tilt;
        }
        EXPECT_GT(HighestRise(before, Look(eye, tilt + 3.0f), falling, nullptr), 0.05f) << "control";
    }
}

TEST(PrecipitationView, NoDirectionOfTheCameraSendsAFlakeUpThroughAnyLens)
{
    const glm::vec3 eye(100.0f, 700.0f, -50.0f);
    for (const f32 fov : { 45.0f, 74.0f, 100.0f }) // picture mode goes to 100
    {
        for (const f32 tilt : { 0.0f, 26.0f, 62.0f, 85.0f })
        {
            const auto before = Look(eye, tilt, 0.0f, glm::radians(fov));
            const glm::vec3 falling = KeepFallingOnScreen({ 0.0f, -6.0f, 0.0f }, before.LowerEdge(), before.UpperEdge());
            u32 kept = 0;
            for (f32 round = 0.0f; round < 360.0f; round += 7.5f)
            {
                for (const f32 aside : { 0.0f, 0.5f, -2.0f })
                {
                    for (const f32 metres : { 0.01f, 0.05f, 4.0f }) // 0.1 m a frame may pass
                    {
                        SCOPED_TRACE(::testing::Message() << "lens " << fov << ", tilt " << tilt << ", way " << round << " degrees from up to forward, aside " << aside << ", " << metres << " m");
                        const f32 up = std::cos(glm::radians(round));
                        const f32 forward = std::sin(glm::radians(round));
                        const glm::vec3 way = metres * glm::normalize(up * before.Up + forward * before.Forward + aside * before.Right);
                        const auto now = Look(eye + way, tilt, 0.0f, glm::radians(fov));
                        const auto carry = CarryWithCamera(before, now, kFrame);
                        EXPECT_LE(HighestRise(before, now, glm::vec3(0.0f), &carry), 1e-4f) << "hanging in a pause";
                        EXPECT_LT(HighestRise(before, now, falling, &carry), 0.0f);

                        // What the camera passes by: all of a slow way that lifts nothing, and its part to the side always.
                        const glm::vec3 passed = now.Position - carry.To;
                        EXPECT_LE(glm::length(passed), 0.1f + 1e-3f);
                        if (metres > 0.1f)
                            continue;
                        EXPECT_NEAR(glm::dot(passed, now.Right), glm::dot(way, now.Right), 2e-4f);
                        if (glm::dot(way, now.LowerEdge()) > 0.0f && glm::dot(way, now.UpperEdge()) > 0.0f)
                        {
                            ++kept;
                            EXPECT_NEAR(glm::distance(passed, way), 0.0f, 2e-4f);
                        }
                        // And of a way that lifts at one edge only, the part along that edge.
                        const f32 along = (glm::dot(now.LowerEdge(), now.Forward) * up + std::abs(forward)) / glm::length(now.LowerEdge());
                        if (aside == 0.0f && up < glm::dot(now.LowerEdge(), now.Forward) * std::abs(forward))
                            EXPECT_NEAR(glm::length(passed), metres * std::max(along, 0.0f), 2e-4f);
                    }
                }
            }
            EXPECT_GT(kept, 20u) << "lens " << fov << ": ways that are left alone";
        }
    }
}

TEST(PrecipitationView, AFrameOfNoLengthAtAllTakesTheSnowAlong)
{
    const auto before = Look({}, 30.0f);
    const auto now = Look({ 0.0f, 500.0f, 0.0f }, 30.0f);
    const glm::vec3 ahead(0.0f, 0.0f, -10.0f);
    for (const f32 seconds : { 0.0f, -1.0f, std::numeric_limits<f32>::quiet_NaN(), std::numeric_limits<f32>::infinity() })
        EXPECT_NEAR(CarryWithCamera(before, now, seconds).Apply(ahead).y, 500.0f, 1e-3f) << seconds;
}

TEST(PrecipitationView, TurningToTheSideSweepsTheSnowAndASlowCameraPassesIt)
{
    const auto before = Look({}, 0.0f);
    const auto turned = CarryWithCamera(before, Look({}, 0.0f, 20.0f), kFrame);
    const glm::vec3 ahead(0.0f, 0.0f, -10.0f);
    EXPECT_NEAR(glm::distance(turned.Apply(ahead), ahead), 0.0f, 1e-3f) << "a look to the side leaves it in the world";

    // A walk forward: a flake below the middle comes towards the eye.
    const auto walk = CarryWithCamera(before, Look({ 0.0f, 0.05f, 0.0f }, 0.0f), kFrame);
    EXPECT_NEAR(glm::distance(walk.Apply(ahead), ahead), 0.0f, 1e-3f) << "a camera that rises slowly leaves it in the world";
    const auto cut = CarryWithCamera(before, Look({ 0.0f, 500.0f, 0.0f }, 0.0f), kFrame);
    EXPECT_NEAR(cut.Apply(ahead).y, 500.0f, 0.11f) << "and one that flies takes it along";
}
