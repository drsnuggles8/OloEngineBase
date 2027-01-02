#include "OloEnginePCH.h"
#include <gtest/gtest.h>

// OLO_TEST_LAYER: shaderpipe

// What stands on the snow hides part of a closed sky from it (#2359): the box integral against a brute-force
// one, which boxes are worth drawing, and that the shader has the same numbers. What it looks like:
// KestrelCloudyShade.MeasureAndVerifyCloudySnowShade.

#include "OloEngine/Renderer/AmbientOccluder.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <numbers>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace OloEngine;

namespace
{
    // The share of cosine-weighted directions over `normal` that meet the box.
    f32 Traced(const glm::vec3& position, const glm::vec3& normal, const glm::vec3& half)
    {
        const glm::vec3 side = glm::normalize(glm::cross(normal, std::abs(normal.x) < 0.9f ? glm::vec3(1, 0, 0) : glm::vec3(0, 0, 1)));
        const glm::vec3 other = glm::cross(normal, side);
        constexpr u32 kRays = 400;
        u32 met = 0;
        for (u32 i = 0; i < kRays; ++i)
        {
            for (u32 j = 0; j < kRays; ++j)
            {
                const f32 r = std::sqrt((static_cast<f32>(i) + 0.5f) / kRays);
                const f32 turn = 2.0f * std::numbers::pi_v<f32> * (static_cast<f32>(j) + 0.5f) / kRays;
                const glm::vec3 way = side * (r * std::cos(turn)) + other * (r * std::sin(turn)) + normal * std::sqrt(1.0f - r * r);
                f32 enter = 0.0f;
                f32 leave = 1e9f;
                for (i32 axis = 0; axis < 3; ++axis)
                {
                    const f32 inverse = 1.0f / (std::abs(way[axis]) > 1e-9f ? way[axis] : 1e-9f);
                    const f32 a = (-half[axis] - position[axis]) * inverse;
                    const f32 b = (half[axis] - position[axis]) * inverse;
                    enter = std::max(enter, std::min(a, b));
                    leave = std::min(leave, std::max(a, b));
                }
                met += enter < leave ? 1u : 0u;
            }
        }
        return static_cast<f32>(met) / static_cast<f32>(kRays * kRays);
    }

    std::string ShaderSource()
    {
        for (const char* path : { "OloEditor/assets/shaders/compute/SphereProxyAO.comp", "assets/shaders/compute/SphereProxyAO.comp" })
        {
            if (std::ifstream file(path); file)
            {
                std::stringstream all;
                all << file.rdbuf();
                return all.str();
            }
        }
        return {};
    }
} // namespace

TEST(AmbientOccluder, ABoxHidesWhatRaysFindHidden)
{
    const glm::vec3 up(0, 1, 0);
    const glm::vec3 house(4.0f, 3.5f, 3.0f);
    const glm::vec3 slope = glm::normalize(glm::vec3(-0.4f, 1.0f, 0.15f));
    struct Case
    {
        glm::vec3 At;
        glm::vec3 Normal;
        glm::vec3 Half;
    };
    for (const auto& [at, normal, half] : std::vector<Case>{
             { { 4.3f, -3.5f, 0.0f }, up, house },    // at the wall
             { { 7.0f, -3.5f, 1.0f }, up, house },    // three metres off
             { { 6.0f, -3.5f, 5.5f }, up, house },    // off the corner
             { { 12.0f, -3.5f, 0.0f }, up, house },   // across the yard
             { { 6.0f, -4.5f, 0.0f }, slope, house }, // below it on a slope
             { { -6.0f, -2.0f, 1.0f }, slope, house },
             { { -4.05f, -2.0f, 0.0f }, slope, house },                 // downhill at a wall that goes on below
             { { 0.4f, -7.0f, 0.3f }, slope, { 1.5f, 6.5f, 1.5f } },    // between the feet of a mast
             { { 0.6f, -0.86f, 0.1f }, up, { 0.27f, 0.86f, 0.24f } } }) // beside somebody
    {
        EXPECT_NEAR(AmbientOccluders::BoxOcclusion(at, normal, half), Traced(at, normal, half), 0.02f)
            << at.x << ' ' << at.y << ' ' << at.z;
    }
}

TEST(AmbientOccluder, ARoofAndAWallKeepTheirOwnLight)
{
    const glm::vec3 half(4.0f, 3.5f, 3.0f);
    EXPECT_NEAR(AmbientOccluders::BoxOcclusion({ 0.0f, 3.6f, 0.0f }, { 0, 1, 0 }, half), 0.0f, 1e-3f);
    EXPECT_NEAR(AmbientOccluders::BoxOcclusion({ 4.05f, 0.0f, 0.0f }, { 1, 0, 0 }, half), 0.0f, 1e-3f);
    EXPECT_FLOAT_EQ(AmbientOccluders::BoxOcclusion({ 1.0f, 0.0f, 0.0f }, { 0, 1, 0 }, half), 0.0f); // inside
}

TEST(AmbientOccluder, AShadeEndsWithoutAnEdge)
{
    const f32 half = 3.5f;
    const f32 reach = 2.0f * half * AmbientOccluders::kReachPerHeight;
    EXPECT_FLOAT_EQ(AmbientOccluders::Reach(0.0f, half), 1.0f);
    EXPECT_NEAR(AmbientOccluders::Reach(reach, half), 0.0f, 1e-6f);
    for (f32 at = 0.0f; at < reach; at += 0.05f)
        EXPECT_LT(AmbientOccluders::Reach(at, half) - AmbientOccluders::Reach(at + 0.05f, half), 0.02f) << at;
}

TEST(AmbientOccluder, TheLargestInThePictureAreKeptAndNobodyPops)
{
    std::vector<AmbientOccluder> boxes;
    for (i32 i = 0; i < 600; ++i)
        boxes.push_back({ { 10.0f + static_cast<f32>(i) * 0.25f, 0.0f, 0.0f }, { 0.27f, 0.86f, 0.24f } });
    boxes.push_back({ { 300.0f, 0.0f, 0.0f }, { 5.0f, 4.0f, 5.0f } });
    boxes.push_back({ { std::nanf(""), 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f } });
    boxes.push_back({ { 12.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 1.0f } });

    std::vector<AmbientOccluders::Packed> packed;
    const auto densityAt = [&packed](f32 x)
    {
        for (const auto& box : packed)
        {
            if (std::abs(box.CenterDensity.x - x) < 1e-3f)
                return box.CenterDensity.w;
        }
        return 0.0f;
    };
    f32 before = -1.0f;
    for (f32 eye = 0.0f; eye < 6.0f; eye += 0.05f)
    {
        AmbientOccluders::Pack(boxes, glm::vec3(eye, 0.0f, 0.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::vec3(0.0f), AmbientOccluders::kMaxBoxes, packed);
        ASSERT_LE(packed.size(), static_cast<sizet>(AmbientOccluders::kMaxBoxes));
        EXPECT_NEAR(densityAt(300.0f), 1.0f, 1e-3f) << "a house goes before people";
        for (const auto& box : packed)
            ASSERT_TRUE(std::isfinite(box.CenterDensity.x) && box.CenterDensity.w > 0.0f);
        const f32 one = densityAt(70.0f);
        if (before >= 0.0f)
            EXPECT_LT(std::abs(one - before), 0.1f) << "its shade came or went at once, eye at " << eye;
        before = one;
    }
}

// One box more than there is room for takes a little shade from the smallest, not all shade from everybody.
TEST(AmbientOccluder, OneBoxTooManyIsNoJump)
{
    constexpr u32 kRoom = AmbientOccluders::kMaxBoxes;
    constexpr u32 kFull = kRoom - AmbientOccluders::kFadingBoxes;
    // The density of each box of `boxes`, 0 for one that is left out.
    const auto densities = [](const std::vector<AmbientOccluder>& boxes)
    {
        std::vector<AmbientOccluders::Packed> packed;
        AmbientOccluders::Pack(boxes, glm::vec3(0.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::vec3(0.0f), kRoom, packed);
        std::vector<f32> shown(boxes.size(), 0.0f);
        for (const auto& box : packed)
        {
            for (sizet i = 0; i < boxes.size(); ++i)
            {
                if (glm::distance(glm::vec3(box.CenterDensity), boxes[i].Center) < 1e-3f)
                    shown[i] = box.CenterDensity.w;
            }
        }
        return shown;
    };
    // On a circle round the eye all look equally large. In the crowd whoever comes next stands nearer than all before.
    const auto onCircle = [](u32 i)
    { return glm::vec3(50.0f * std::cos(static_cast<f32>(i) * 0.018f), 0.0f, 50.0f * std::sin(static_cast<f32>(i) * 0.018f)); };
    const auto inCrowd = [](u32 i)
    { return glm::vec3(static_cast<f32>(i % 16) * 0.1f, 0.0f, -90.0f + 0.1f * static_cast<f32>(i)); };
    for (const auto& place : { std::function<glm::vec3(u32)>(onCircle), std::function<glm::vec3(u32)>(inCrowd) })
    {
        std::vector<AmbientOccluder> boxes{ { { 0.0f, 20.0f, -60.0f }, { 5.0f, 4.0f, 5.0f } } }; // a house
        std::vector<f32> before = densities(boxes);
        for (u32 people = 1; people < kRoom + 80; ++people)
        {
            boxes.push_back({ place(people), { 0.27f, 0.86f, 0.24f } });
            const std::vector<f32> now = densities(boxes);
            EXPECT_NEAR(now[0], 1.0f, 1e-5f) << "the house keeps its shade among " << people;
            f32 all = 0.0f;
            for (sizet i = 0; i < before.size(); ++i)
            {
                EXPECT_LE(std::abs(now[i] - before[i]), 1.01f / AmbientOccluders::kFadingBoxes) << people << " people, number " << i;
                all += now[i];
            }
            EXPECT_GE(all, static_cast<f32>(std::min(people, kFull)) - 0.01f) << people;
            before = now;
        }
    }
}

// A crowd of many more than can be drawn, all about as large in the picture, seen by a camera that moves, in front of
// somebody who comes and goes: nobody's shade jumps.
TEST(AmbientOccluder, ACrowdKeepsItsShadeWhileTheCameraMoves)
{
    constexpr u32 kPeople = 600;
    const auto most = [](bool named, const std::function<std::pair<glm::vec3, f32>(u32)>& camera, bool coming)
    {
        std::vector<AmbientOccluder> boxes;
        for (u32 i = 0; i < kPeople; ++i)
        {
            const f32 turn = static_cast<f32>(i) * 0.0009f - 0.27f;
            const f32 away = 50.0f + 0.01f * static_cast<f32>(i % 7);
            boxes.push_back({ { away * std::sin(turn), 0.0f, -away * std::cos(turn) }, { 0.27f, 0.86f, 0.24f }, { 1.0f, 0.0f }, 1.0f, named ? i + 1 : 0 });
        }
        const glm::mat4 projection = glm::perspective(glm::radians(45.0f), 16.0f / 9.0f, 0.1f, 1000.0f);
        std::vector<f32> before;
        f32 jump = 0.0f;
        for (u32 step = 0; step < 120; ++step)
        {
            const auto [eye, yaw] = camera(step);
            const glm::mat4 view = glm::rotate(glm::mat4(1.0f), yaw, glm::vec3(0.0f, 1.0f, 0.0f)) * glm::translate(glm::mat4(1.0f), -eye);
            std::vector<AmbientOccluder> present = boxes;
            if (coming && step % 2)
                present.insert(present.begin(), { { 0.0f, 0.0f, -30.0f }, { 0.27f, 0.86f, 0.24f }, { 1.0f, 0.0f }, 1.0f, named ? 7777u : 0u });
            std::vector<AmbientOccluders::Packed> packed;
            AmbientOccluders::Pack(present, eye, view, projection, glm::vec3(0.0f), AmbientOccluders::kMaxBoxes, packed);
            EXPECT_LE(packed.size(), static_cast<sizet>(AmbientOccluders::kMaxBoxes));
            std::vector<f32> now(boxes.size(), 0.0f);
            for (const auto& box : packed)
            {
                const glm::vec3 at(glm::inverse(view) * glm::vec4(glm::vec3(box.CenterDensity), 1.0f));
                for (sizet i = 0; i < boxes.size(); ++i)
                {
                    if (glm::distance(at, boxes[i].Center) < 0.01f)
                        now[i] = box.CenterDensity.w;
                }
            }
            for (sizet i = 0; i < before.size(); ++i)
                jump = std::max(jump, std::abs(now[i] - before[i]));
            before = std::move(now);
        }
        return jump;
    };
    const auto sideways = [](u32 step)
    { return std::pair(glm::vec3(-3.0f + 0.05f * static_cast<f32>(step), 0.0f, 0.0f), 0.0f); };
    const auto forwards = [](u32 step)
    { return std::pair(glm::vec3(0.02f * static_cast<f32>(step), 0.0f, -0.1f * static_cast<f32>(step)), 0.0f); };
    const auto turning = [](u32 step)
    { return std::pair(glm::vec3(0.0f), 0.002f * static_cast<f32>(step)); };
    const auto still = [](u32)
    { return std::pair(glm::vec3(0.0f), 0.0f); };
    EXPECT_LT(most(true, sideways, false), 0.1f);
    EXPECT_LT(most(true, forwards, false), 0.1f);
    EXPECT_LT(most(true, turning, false), 0.1f);
    EXPECT_LT(most(true, still, true), 1.01f / AmbientOccluders::kFadingBoxes);
    // By size alone, which is what the keys are for.
    EXPECT_GT(most(false, sideways, false), 0.5f);
}

// A picture put together from tiles: the projection of each looks past the middle.
TEST(AmbientOccluder, ATileOfAPictureHasWhatIsInIt)
{
    const auto count = [](const glm::mat4& projection, const glm::vec3& at)
    {
        const std::vector<AmbientOccluder> boxes{ { at, { 0.27f, 0.86f, 0.24f } } };
        std::vector<AmbientOccluders::Packed> packed;
        AmbientOccluders::Pack(boxes, glm::vec3(0.0f), glm::mat4(1.0f), projection, glm::vec3(0.0f), 8, packed);
        return packed.size();
    };
    for (const f32 y : { 1.0f, -1.0f })
    {
        glm::mat4 whole = glm::perspective(glm::radians(60.0f), 1.0f, 0.1f, 1000.0f);
        whole[1][1] *= y;
        // The right half and the left half of it.
        const glm::mat4 right = glm::translate(glm::mat4(1.0f), { -1.0f, 0.0f, 0.0f }) * glm::scale(glm::mat4(1.0f), { 2.0f, 1.0f, 1.0f }) * whole;
        const glm::mat4 left = glm::translate(glm::mat4(1.0f), { 1.0f, 0.0f, 0.0f }) * glm::scale(glm::mat4(1.0f), { 2.0f, 1.0f, 1.0f }) * whole;
        const glm::vec3 atTheRight(20.0f, 0.0f, -40.0f);
        EXPECT_EQ(count(whole, atTheRight), 1u);
        EXPECT_EQ(count(right, atTheRight), 1u);
        EXPECT_EQ(count(left, atTheRight), 0u);
        const glm::vec3 inTheMiddle(0.5f, 0.0f, -40.0f);
        EXPECT_EQ(count(right, inTheMiddle), 1u);
        EXPECT_EQ(count(left, inTheMiddle), 1u) << "its shade reaches over the seam";
    }
}

// A crowd behind the camera is near, and large by its distance, but takes no house's place.
TEST(AmbientOccluder, NobodyOutOfThePictureTakesAPlaceInIt)
{
    std::vector<AmbientOccluder> boxes;
    for (i32 i = 0; i < 300; ++i)
        boxes.push_back({ { static_cast<f32>(i % 20) - 10.0f, 0.0f, 12.0f + static_cast<f32>(i / 20) * 0.1f }, { 0.27f, 0.86f, 0.24f } });
    for (i32 i = 0; i < 300; ++i)
        boxes.push_back({ { 30.0f, 0.0f, -3.0f - static_cast<f32>(i) * 0.02f }, { 0.27f, 0.86f, 0.24f } });
    boxes.push_back({ { 0.0f, 0.0f, -150.0f }, { 5.0f, 4.0f, 5.0f } });
    boxes.push_back({ { 0.0f, 0.0f, 4.0f }, { 5.0f, 4.0f, 5.0f } }); // behind, but its shade reaches into the picture

    const glm::mat4 projection = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 1000.0f);
    // The second as Vulkan has it, with its Y turned over.
    for (const f32 y : { 1.0f, -1.0f })
    {
        glm::mat4 drawn = projection;
        drawn[1][1] *= y;
        std::vector<AmbientOccluders::Packed> packed;
        AmbientOccluders::Pack(boxes, glm::vec3(0.0f), glm::mat4(1.0f), drawn, glm::vec3(0.0f), AmbientOccluders::kMaxBoxes, packed);
        ASSERT_EQ(packed.size(), 2u);
        for (const auto& [box, z] : { std::pair{ packed[0], -150.0f }, std::pair{ packed[1], 4.0f } })
        {
            EXPECT_NEAR(box.CenterDensity.x, 0.0f, 1e-5f);
            EXPECT_NEAR(box.CenterDensity.y, 0.0f, 1e-5f);
            EXPECT_NEAR(box.CenterDensity.z, z, 1e-4f);
            EXPECT_NEAR(box.CenterDensity.w, 1.0f, 1e-5f);
        }
    }
}

// The shader squares the height: one this thin came out as 0 / 0 and blackened its tiles.
TEST(AmbientOccluder, AThinOrEndlessBoxIsNone)
{
    std::vector<AmbientOccluders::Packed> packed;
    for (const glm::vec3& half : { glm::vec3(2.0f, 1e-22f, 2.0f), glm::vec3(1e-22f, 2.0f, 2.0f), glm::vec3(2.0f, 2.0f, 1e-22f), glm::vec3(1e30f) })
    {
        const std::vector<AmbientOccluder> boxes{ { { 0.0f, 0.0f, -5.0f }, half } };
        AmbientOccluders::Pack(boxes, glm::vec3(0.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::vec3(0.0f), 8, packed);
        EXPECT_TRUE(packed.empty()) << half.x << " " << half.y << " " << half.z;
    }
}

TEST(AmbientOccluder, TheBoxTurnsWithItsAxis)
{
    const std::vector<AmbientOccluder> boxes{ { { 5.0f, 1.0f, 2.0f }, { 3.0f, 2.0f, 1.0f }, { 0.0f, 2.0f }, 0.5f } };
    std::vector<AmbientOccluders::Packed> packed;
    AmbientOccluders::Pack(boxes, glm::vec3(0.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::vec3(1.0f, 0.0f, 0.0f), 8, packed);
    ASSERT_EQ(packed.size(), 1u);
    EXPECT_NEAR(glm::distance(packed[0].CenterDensity, glm::vec4(4.0f, 1.0f, 2.0f, 0.5f)), 0.0f, 1e-5f);
    EXPECT_NEAR(glm::distance(packed[0].AxisXHeight, glm::vec4(0.0f, 0.0f, 2.0f, 3.0f)), 0.0f, 1e-5f);
    EXPECT_NEAR(glm::distance(packed[0].AxisZ, glm::vec4(-1.0f, 0.0f, 0.0f, 1.0f)), 0.0f, 1e-5f);
    // The shader takes Y as cross(Z, X): up.
    EXPECT_GT(glm::cross(glm::vec3(packed[0].AxisZ), glm::vec3(packed[0].AxisXHeight)).y, 0.0f);
}

TEST(AmbientOccluder, TheShaderHasTheSameNumbers)
{
    const std::string source = ShaderSource();
    ASSERT_FALSE(source.empty());
    std::ostringstream reach;
    reach << "#define OLO_SPA_REACH       " << AmbientOccluders::kReachPerHeight << "\n";
    EXPECT_NE(source.find("#define OLO_SPA_MAX_BOXES   " + std::to_string(AmbientOccluders::kMaxBoxes) + "\n"), std::string::npos);
    EXPECT_NE(source.find(reach.str()), std::string::npos);
    EXPECT_NE(source.find("vec4 u_Boxes[3 * OLO_SPA_MAX_BOXES];"), std::string::npos);
    EXPECT_EQ(UBOStructures::SphereProxyAOUBO{}.Boxes.size(), 3u * AmbientOccluders::kMaxBoxes);
    for (const char* line : { "(0.8543985 + (0.4965155 + 0.0145206 * y) * y) / (3.4175940 + (4.1616724 + y) * y)", "- 0.3) / 0.7" })
        EXPECT_NE(source.find(line), std::string::npos) << line;
}
