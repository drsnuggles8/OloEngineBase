// OLO_TEST_LAYER: L1
// =============================================================================
// CascadeLayoutTest.cpp
//
// Where the sun's cascades end when a light authors its first one (#2215,
// CascadeLayout.h), and how far the receiver offset that goes with it moves a
// shadow (PBRCommon.glsl's oloCascadeReceiver, mirrored here). Together they
// decide whether a door lamp 35 cm in front of its wall throws a shadow.
// =============================================================================

#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "OloEngine/Renderer/Shadow/CascadeLayout.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>

using namespace OloEngine; // NOLINT(google-build-using-namespace)

namespace
{
    // A valley kilometres deep, seen by a game camera.
    constexpr f32 kNear = 0.5f;
    constexpr f32 kFar = 50000.0f;
    constexpr f32 kShadowDistance = 1800.0f;
    constexpr f32 kAuthoredReach = 25.0f;
    constexpr u32 kResolution = 4096;
    const glm::vec3 kSun = -glm::normalize(glm::vec3(0.2575f, 0.5781f, 0.7742f));

    [[nodiscard]] ShadowSettings ValleySettings(f32 firstCascade)
    {
        ShadowSettings settings;
        settings.Resolution = kResolution;
        settings.MaxShadowDistance = kShadowDistance;
        settings.CascadeSplitLambda = 0.8f;
        settings.FirstCascadeDistance = firstCascade;
        settings.CascadeCache.Enabled = false;
        return settings;
    }

    void Compute(ShadowMap& shadowMap, std::optional<f32> height)
    {
        const glm::mat4 view = glm::lookAt(glm::vec3(0.0f, 1.7f, 9.8f), glm::vec3(0.0f, 1.5f, 4.9f), glm::vec3(0, 1, 0));
        const glm::mat4 projection = glm::perspective(glm::radians(46.0f), 16.0f / 9.0f, kNear, kFar);
        shadowMap.ComputeCSMCascades(kSun, view, projection, kNear, kFar, height);
    }

    [[nodiscard]] f32 TexelMetres(const glm::mat4& lightSpace)
    {
        return 2.0f / (static_cast<f32>(kResolution) *
                       glm::length(glm::vec3(lightSpace[0][0], lightSpace[1][0], lightSpace[2][0])));
    }

    // oloCascadeReceiver: how far the receiver moves along its normal.
    [[nodiscard]] f32 ReceiverOffset(const glm::mat4& lightSpace, const glm::vec3& normal, f32 metres, f32 texels)
    {
        const glm::vec3 row2(lightSpace[0][2], lightSpace[1][2], lightSpace[2][2]);
        const f32 cosine = glm::dot(normal, row2) / glm::length(row2);
        return metres + texels * TexelMetres(lightSpace) * std::sqrt(std::max(1.0f - cosine * cosine, 0.0f));
    }
} // namespace

TEST(CascadeLayout, EachCascadeReachesOneConstantFactorFurther)
{
    const auto ends = CascadeLayout::FarEnds<4>(kAuthoredReach, kNear, kShadowDistance);
    EXPECT_FLOAT_EQ(ends[0], kAuthoredReach);
    EXPECT_FLOAT_EQ(ends[3], kShadowDistance);
    const f32 factor = ends[1] / ends[0];
    EXPECT_NEAR(factor, std::cbrt(kShadowDistance / kAuthoredReach), 1.0e-3f);
    EXPECT_NEAR(ends[2] / ends[1], factor, 1.0e-3f);
    EXPECT_NEAR(ends[3] / ends[2], factor, 1.0e-3f);
}

TEST(CascadeLayout, TheFirstCascadeStaysBetweenTheNearPlaneAndTheShadowDistance)
{
    const auto behindTheNearPlane = CascadeLayout::FarEnds<4>(0.1f, 2.0f, 200.0f);
    EXPECT_FLOAT_EQ(behindTheNearPlane[0], 4.0f);
    const auto beyondTheShadows = CascadeLayout::FarEnds<4>(900.0f, 0.1f, 200.0f);
    EXPECT_FLOAT_EQ(beyondTheShadows[0], 100.0f);
    for (sizet i = 1; i < 4; ++i)
        EXPECT_GT(beyondTheShadows[i], beyondTheShadows[i - 1]);
}

TEST(CascadeLayout, TheFirstCascadeCoversTheGroundBelowAHighCamera)
{
    i32 step = 0;
    for (const f32 height : { 0.0f, 1.7f, 12.0f })
    {
        step = CascadeLayout::NextStep(step, kAuthoredReach, height);
        EXPECT_EQ(step, 0) << height << " m: the authored reach covers it";
    }
    for (const f32 height : { 20.0f, 80.0f, 300.0f, 900.0f })
    {
        step = CascadeLayout::NextStep(step, kAuthoredReach, height);
        const f32 reach = CascadeLayout::ReachOfStep(kAuthoredReach, step);
        EXPECT_GE(reach, CascadeLayout::kReachPerMetreOfHeight * height) << height;
        EXPECT_LT(reach, 1.5f * CascadeLayout::kReachPerMetreOfHeight * height) << height << " m: a step too many";
    }
    step = CascadeLayout::NextStep(step, kAuthoredReach, 1.7f);
    EXPECT_EQ(step, 0) << "back on the ground";
    EXPECT_EQ(CascadeLayout::NextStep(3, kAuthoredReach, std::numeric_limits<f32>::quiet_NaN()), 0);
    EXPECT_EQ(CascadeLayout::NextStep(0, kAuthoredReach, std::numeric_limits<f32>::max()), CascadeLayout::kMaxSteps);
}

TEST(CascadeLayout, ACameraThatHoversKeepsItsCascades)
{
    // Every change of size moves every shadow edge by up to a texel. A camera that bobs by 2 % of its height across
    // the boundary of a step may change once, and not again.
    const f32 boundary = CascadeLayout::ReachOfStep(kAuthoredReach, 3) / CascadeLayout::kReachPerMetreOfHeight;
    i32 step = CascadeLayout::NextStep(0, kAuthoredReach, 0.98f * boundary);
    i32 changes = 0;
    for (i32 frame = 0; frame < 400; ++frame)
    {
        const f32 height = boundary * (1.0f + 0.02f * std::sin(0.3f * static_cast<f32>(frame)));
        const i32 next = CascadeLayout::NextStep(step, kAuthoredReach, height);
        changes += next != step ? 1 : 0;
        step = next;
    }
    EXPECT_LE(changes, 1);
}

TEST(CascadeLayout, ADoorLampThrowsItsShadowOnTheWall)
{
    // A wall that faces +Z, its lamp 35 cm in front of it: along the light that is 45 cm. The light gets through when
    // the bias is larger. The first arm is the start valley before #2215: lambda 0.8, 8 texels, 10 cm.
    const glm::vec3 wall(0, 0, 1);
    const f32 lampAlongTheLight = 0.35f / glm::dot(-kSun, wall);

    ShadowMap before;
    before.SetSettings(ValleySettings(0.0f));
    Compute(before, 1.7f);
    const f32 oldTexel = TexelMetres(before.GetCSMMatrix(0));
    const f32 oldReach = 8.0f * oldTexel + ReceiverOffset(before.GetCSMMatrix(0), wall, 0.1f, 0.0f) / glm::dot(-kSun, wall);
    EXPECT_GT(oldReach, lampAlongTheLight) << "the control no longer loses the shadow";

    ShadowMap after;
    after.SetSettings(ValleySettings(kAuthoredReach));
    Compute(after, 1.7f);
    const glm::mat4& first = after.GetCSMMatrix(0);
    EXPECT_LT(TexelMetres(first), 0.018f);
    const f32 reach = 1.0f * TexelMetres(first) + ReceiverOffset(first, wall, 0.0f, 2.5f) / glm::dot(-kSun, wall);
    EXPECT_LT(reach, 0.2f * lampAlongTheLight) << "within a fifth of the way the shadow must begin";
}

TEST(CascadeLayout, TheReceiverOffsetClearsFlatGroundUnderAnySun)
{
    // A plane at angle t to the light, read r texels to the side, lies r * texel * tan(t) deeper or shallower. An offset
    // of k * sin(t) texels along the normal raises the receiver by k * tan(t) texels along the light, so the filter's
    // reach of 2 texels is clear for k = 2.5 at every height of the sun. 8 texels of depth alone are not, below 14 degrees.
    ShadowMap shadowMap;
    shadowMap.SetSettings(ValleySettings(kAuthoredReach));
    Compute(shadowMap, 1.7f);
    const f32 texel = TexelMetres(shadowMap.GetCSMMatrix(0));
    for (const f32 sunHeight : { 3.0f, 10.0f, 15.0f, 35.0f, 60.0f, 89.0f })
    {
        const f32 t = glm::radians(90.0f - sunHeight);
        const f32 offset = 2.5f * texel * std::sin(t);
        EXPECT_GE(offset / std::cos(t), 2.0f * texel * std::tan(t)) << sunHeight << " degrees";
        EXPECT_LE(offset, 2.5f * texel * 1.0001f) << "the shadow moves by more than the offset's texels";
    }
}

TEST(CascadeLayout, WhereNoGroundAnswersTheCascadesKeepTheirSize)
{
    ShadowMap shadowMap;
    shadowMap.SetSettings(ValleySettings(kAuthoredReach));
    Compute(shadowMap, 200.0f);
    const f32 high = shadowMap.GetCascadeTexelWorldSize(0) > 0.0f ? shadowMap.GetCascadeTexelWorldSize(0)
                                                                  : TexelMetres(shadowMap.GetCSMMatrix(0));
    EXPECT_GT(high, 0.15f);
    Compute(shadowMap, std::nullopt); // the camera has left the height field, not come down
    EXPECT_FLOAT_EQ(TexelMetres(shadowMap.GetCSMMatrix(0)), high);
    shadowMap.ResetCachedCascadeState();
    Compute(shadowMap, std::nullopt);
    EXPECT_LT(TexelMetres(shadowMap.GetCSMMatrix(0)), 0.018f) << "a restart begins from the authored reach";
}
