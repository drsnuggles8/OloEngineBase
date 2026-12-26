// OLO_TEST_LAYER: L1
//
// The CPU mirror of OloEditor/assets/shaders/include/DecalReceiverFacing.glsl:
// oloDecalStepCrossesSilhouette and oloDecalCoversReceiver decide where every decal
// fragment shader draws (DecalComponent::m_NormalAngleThreshold). These tests pin the
// math: the angle test, the silhouette fail-open measured in pixel footprints for
// perspective and orthographic cameras, the render-origin add-back, and the early
// returns. A counted text guard ties the mirror to the shader's lines, so an edit to
// either side fails here until both agree.

#include "OloEnginePCH.h"

#include "OloEngine/Renderer/PlantEntityID.h"

#include <gtest/gtest.h>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;

        // ── The mirror (keep in step with DecalReceiverFacing.glsl) ──
        constexpr f32 kSilhouetteDepthStep = 64.0f;

        struct Camera
        {
            glm::mat4 Projection{ 1.0f };
            glm::mat4 View{ 1.0f };
            glm::vec3 Position{ 0.0f }; // relative to the render origin, as the UBO carries it
            glm::vec3 RenderOrigin{ 0.0f };
        };

        bool StepCrossesSilhouette(glm::vec3 step, glm::vec3 ray)
        {
            const f32 along = std::abs(glm::dot(step, ray));
            const f32 across = glm::length(step - glm::dot(step, ray) * ray);
            return along > kSilhouetteDepthStep * across;
        }

        bool CoversReceiver(const Camera& camera, glm::vec3 dpdx, glm::vec3 dpdy, glm::vec3 worldPos, const glm::mat4& inverseDecalTransform,
                            f32 threshold)
        {
            if (threshold <= 0.0f)
                return true;
            glm::vec3 ray;
            if (std::abs(camera.Projection[2][3]) < 0.5f)
                ray = -glm::vec3(camera.View[0][2], camera.View[1][2], camera.View[2][2]);
            else
                ray = worldPos - (camera.Position + camera.RenderOrigin);
            if (!(glm::dot(ray, ray) > 1e-20f))
                return true;
            ray = glm::normalize(ray);
            if (StepCrossesSilhouette(dpdx, ray) || StepCrossesSilhouette(dpdy, ray))
                return true;
            const glm::vec3 receiverNormal = glm::cross(dpdx, dpdy);
            const glm::vec3 projectionAxis(inverseDecalTransform[0][1], inverseDecalTransform[1][1], inverseDecalTransform[2][1]);
            const f32 scale = glm::length(receiverNormal) * glm::length(projectionAxis);
            if (!(scale > 1e-20f))
                return true;
            return std::abs(glm::dot(receiverNormal, projectionAxis)) >= threshold * scale;
        }

        // ── Scenes ──
        constexpr f32 kThreshold = 0.2f;  // the terrain overlay's default
        const glm::mat4 kTopDown{ 1.0f }; // an unrotated decal box projects along y

        // A camera at an absolute position looking at a target, with a render origin.
        Camera Perspective(glm::vec3 absolute, glm::vec3 target, glm::vec3 origin = glm::vec3(0.0f))
        {
            Camera camera;
            camera.Projection = glm::perspective(glm::radians(50.0f), 1.0f, 0.1f, 5000.0f);
            camera.View = glm::lookAt(absolute - origin, target - origin, glm::vec3(0.0f, 1.0f, 0.0f));
            camera.Position = absolute - origin;
            camera.RenderOrigin = origin;
            return camera;
        }

        Camera Orthographic(glm::vec3 absolute, glm::vec3 target)
        {
            Camera camera;
            camera.Projection = glm::ortho(-10.0f, 10.0f, -10.0f, 10.0f, 0.1f, 1000.0f);
            camera.View = glm::lookAt(absolute, target, glm::vec3(0.0f, 1.0f, 0.0f));
            camera.Position = absolute;
            return camera;
        }

        // The world-space steps of one pixel across a wall in the plane x = 0, seen from a
        // camera on the +x side: one footprint along z and along y.
        struct Steps
        {
            glm::vec3 X;
            glm::vec3 Y;
        };
        Steps WallSteps(f32 footprint)
        {
            return { glm::vec3(0.0f, 0.0f, footprint), glm::vec3(0.0f, footprint, 0.0f) };
        }

        // A wall in the plane z = 0 seen from a camera `degrees` off its plane: the screen
        // step along the wall's horizontal axis spans cot(degrees) footprints along the ray.
        Steps GrazingSteps(glm::vec3 ray, f32 degrees, f32 footprint)
        {
            const glm::vec3 alongWall(ray.x, 0.0f, 0.0f);
            const f32 cotangent = 1.0f / std::tan(glm::radians(degrees));
            const glm::vec3 x = glm::normalize(alongWall) * footprint * std::sqrt(1.0f + cotangent * cotangent);
            return { x, glm::vec3(0.0f, footprint, 0.0f) };
        }

        fs::path FindShader(std::string_view relative)
        {
            fs::path candidate = fs::current_path();
            for (int depth = 0; depth < 6; ++depth)
            {
                for (const fs::path& prefix : { fs::path("OloEditor"), fs::path() })
                {
                    const fs::path path = candidate / prefix / "assets" / "shaders" / fs::path(relative);
                    if (fs::exists(path))
                        return path;
                }
                if (!candidate.has_parent_path() || candidate == candidate.parent_path())
                    break;
                candidate = candidate.parent_path();
            }
            return {};
        }

        std::string ReadText(const fs::path& path)
        {
            std::ifstream file(path);
            std::stringstream buffer;
            buffer << file.rdbuf();
            return buffer.str();
        }

        sizet Count(std::string_view text, std::string_view needle)
        {
            sizet count = 0;
            for (sizet at = text.find(needle); at != std::string_view::npos; at = text.find(needle, at + needle.size()))
                ++count;
            return count;
        }
    } // namespace

    TEST(DecalReceiverFacing, AContinuousWallIsRejectedAtEveryDistanceInPerspective)
    {
        for (const f32 distance : { 0.5f, 5.0f, 50.0f, 500.0f })
        {
            const Camera camera = Perspective({ distance, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f });
            const Steps steps = WallSteps(distance * 0.002f);
            EXPECT_FALSE(CoversReceiver(camera, steps.X, steps.Y, glm::vec3(0.0f), kTopDown, kThreshold)) << "distance " << distance;
            EXPECT_TRUE(CoversReceiver(camera, steps.X, steps.Y, glm::vec3(0.0f), kTopDown, 0.0f)) << "threshold 0 covers everything";
        }
    }

    // The case a distance-based silhouette test got wrong: a 20 m orthographic view 0.5 m
    // from the wall has a footprint (0.078 m) large next to the distance.
    TEST(DecalReceiverFacing, AContinuousWallIsRejectedAtEveryDistanceInOrthographic)
    {
        for (const f32 distance : { 0.5f, 5.0f, 500.0f })
        {
            const Camera camera = Orthographic({ distance, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f });
            ASSERT_LT(std::abs(camera.Projection[2][3]), 0.5f) << "glm::ortho has no perspective divide";
            const Steps steps = WallSteps(20.0f / 256.0f);
            EXPECT_FALSE(CoversReceiver(camera, steps.X, steps.Y, glm::vec3(0.0f), kTopDown, kThreshold)) << "distance " << distance;
        }
    }

    TEST(DecalReceiverFacing, AFloorIsCoveredFromAnyCamera)
    {
        const Camera camera = Perspective({ 10.0f, 10.0f, 0.0f }, { 0.0f, 0.0f, 0.0f });
        EXPECT_TRUE(CoversReceiver(camera, { 0.02f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.02f }, glm::vec3(0.0f), kTopDown, kThreshold));
    }

    // Within about 0.9 degrees of the ray a step is taken for a silhouette and kept
    // (fail-open); at 2 degrees the wall is a surface and is tested, so rejected.
    TEST(DecalReceiverFacing, OnlyAReceiverWithinTheCutoffOfTheRayFailsOpen)
    {
        // The wall is the plane z = 0; the camera looks at its origin `degrees` off it.
        const auto expect = [](f32 degrees, bool failsOpen)
        {
            const f32 angle = glm::radians(degrees);
            const glm::vec3 camera = 40.0f * glm::vec3(-std::cos(angle), 0.0f, std::sin(angle));
            const Camera view = Perspective(camera, { 0.0f, 0.0f, 0.0f });
            const glm::vec3 ray = glm::normalize(glm::vec3(0.0f) - camera);
            const Steps steps = GrazingSteps(ray, degrees, 0.05f);
            EXPECT_EQ(StepCrossesSilhouette(steps.X, ray), failsOpen) << degrees << " degrees";
            EXPECT_EQ(CoversReceiver(view, steps.X, steps.Y, glm::vec3(0.0f), kTopDown, kThreshold), failsOpen) << degrees << " degrees";
        };
        expect(0.5f, true);  // cot 0.5 degrees: about 115 footprints, past 64
        expect(2.0f, false); // cot 2 degrees: about 29 footprints, short of 64: tested, and a wall is rejected
    }

    TEST(DecalReceiverFacing, ADepthStepAcrossASilhouetteStaysCovered)
    {
        const Camera camera = Perspective({ 20.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f });
        const glm::vec3 ray(-1.0f, 0.0f, 0.0f);
        const glm::vec3 step = ray * 8.0f + glm::vec3(0.0f, 0.0f, 0.04f); // 8 m behind, one footprint across
        EXPECT_TRUE(CoversReceiver(camera, step, { 0.0f, 0.04f, 0.0f }, glm::vec3(0.0f), kTopDown, kThreshold));
    }

    // The fragment's position is absolute and the UBO camera relative: the ray must be
    // taken from the camera moved back to absolute.
    TEST(DecalReceiverFacing, ThePerspectiveRayAddsTheRenderOriginBack)
    {
        const glm::vec3 origin(4000.0f, 0.0f, -3000.0f);
        const glm::vec3 wallPoint = origin + glm::vec3(0.0f, 0.0f, 0.0f);
        const glm::vec3 absoluteCamera = origin + glm::vec3(-40.0f, 0.0f, 0.35f); // 0.5 degrees off the wall's plane
        const Camera camera = Perspective(absoluteCamera, wallPoint, origin);
        const glm::vec3 ray = glm::normalize(wallPoint - absoluteCamera);
        const Steps steps = GrazingSteps(ray, 0.5f, 0.05f);
        EXPECT_TRUE(CoversReceiver(camera, steps.X, steps.Y, wallPoint, kTopDown, kThreshold)) << "a grazing step fails open";

        // The negative control: without the add-back the ray runs from the wrong place and
        // the same step is tested, and rejected, as a wall.
        Camera wrong = camera;
        wrong.RenderOrigin = glm::vec3(0.0f);
        EXPECT_FALSE(CoversReceiver(wrong, steps.X, steps.Y, wallPoint, kTopDown, kThreshold));
    }

    TEST(DecalReceiverFacing, UntrustworthyInputsKeepTheFragment)
    {
        const Camera camera = Perspective({ 10.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f });
        const Steps wall = WallSteps(0.02f);
        EXPECT_TRUE(CoversReceiver(camera, wall.X, wall.Y, glm::vec3(0.0f), kTopDown, 0.0f)) << "threshold 0";
        EXPECT_TRUE(CoversReceiver(camera, wall.X, wall.Y, camera.Position, kTopDown, kThreshold)) << "a zero view ray";
        EXPECT_TRUE(CoversReceiver(camera, wall.X, wall.X, glm::vec3(0.0f), kTopDown, kThreshold)) << "parallel steps: no normal";
        EXPECT_TRUE(CoversReceiver(camera, wall.X, wall.Y, glm::vec3(0.0f), glm::mat4(0.0f), kThreshold)) << "no projection axis";
    }

    // The mirror above is this shader's math: each line it copies appears exactly once,
    // and each decal fragment shader calls the test exactly once.
    TEST(DecalReceiverFacing, TheMirrorMatchesTheShader)
    {
        const fs::path include = FindShader("include/DecalReceiverFacing.glsl");
        ASSERT_FALSE(include.empty()) << "DecalReceiverFacing.glsl not found from " << fs::current_path();
        const std::string text = ReadText(include);
        for (const std::string_view line : {
                 "const float OLO_DECAL_SILHOUETTE_DEPTH_STEP = 64.0;",
                 "float along = abs(dot(step, ray));",
                 "float across = length(step - dot(step, ray) * ray);",
                 "return along > OLO_DECAL_SILHOUETTE_DEPTH_STEP * across;",
                 "if (threshold <= 0.0)",
                 "if (abs(u_Projection[2][3]) < 0.5)",
                 "ray = -vec3(u_View[0][2], u_View[1][2], u_View[2][2]);",
                 "ray = worldPos - (u_CameraPosition + u_RenderOrigin);",
                 "if (!(dot(ray, ray) > 1e-20))",
                 "if (oloDecalStepCrossesSilhouette(dpdx, ray) || oloDecalStepCrossesSilhouette(dpdy, ray))",
                 "vec3 projectionAxis = vec3(inverseDecalTransform[0][1], inverseDecalTransform[1][1], inverseDecalTransform[2][1]);",
                 "if (!(scale > 1e-20))",
                 "return abs(dot(receiverNormal, projectionAxis)) >= threshold * scale;",
             })
        {
            EXPECT_EQ(Count(text, line), 1u) << "the shader line the mirror copies: " << line;
        }
        for (const std::string_view shader : { "Decal.glsl", "Decal_GBuffer.glsl", "Decal_GBuffer_Emissive.glsl", "Decal_GBuffer_Normal.glsl",
                                               "Decal_GBuffer_RMA.glsl", "Decal_OIT.glsl" })
        {
            const fs::path path = FindShader(shader);
            ASSERT_FALSE(path.empty()) << shader;
            EXPECT_EQ(Count(ReadText(path), "oloDecalCoversReceiver(dpdx, dpdy, worldPos, u_InverseDecalTransform, u_DecalParams.y)"), 1u)
                << shader << " must test its receiver exactly once";
        }
    }

    // A transparent decal asks whose pixel it paints before it judges the pixel's direction, which means
    // nothing in a crown or in a quad that spans a crown and the ground (#2282). The plants' ID
    // is the C++ side's, and the selection outline reads it back.
    TEST(DecalReceiverFacing, ATransparentDecalAsksWhosePixelItIsFirst)
    {
        for (const i32 id : { -1, 0, 1, 1048574, std::numeric_limits<i32>::max(), std::numeric_limits<i32>::min() })
            EXPECT_EQ(PlantEntityID(PlantEntityID(id)), id);
        const auto textOf = [](std::string_view shader)
        {
            const fs::path path = FindShader(shader);
            EXPECT_FALSE(path.empty()) << shader;
            return path.empty() ? std::string{} : ReadText(path);
        };
        EXPECT_EQ(Count(textOf("include/DecalReceiverEntity.glsl"), "entity != -2 - u_DecalReceiver.y"), 1u);
        EXPECT_EQ(Count(textOf("JumpFlood_Init.glsl"), "isSelected(entityID) || isSelected(-2 - entityID)"), 1u);
        for (const std::string_view shader : { "Decal.glsl", "Decal_OIT.glsl" })
        {
            const std::string text = textOf(shader);
            const sizet asks = text.find("if (!oloDecalPaintsEntity(entity))"), judges = text.find("else if (!oloDecalCoversReceiver(");
            ASSERT_NE(asks, std::string::npos) << shader;
            ASSERT_NE(judges, std::string::npos) << shader << " judges the direction of a pixel beside a plant";
            EXPECT_LT(asks, judges) << shader;
            EXPECT_EQ(Count(text, "besidePlants = oloDecalBesidePlants(entity, entityPixel);"), 1u) << shader;
        }
        for (const std::string_view shader : { "Foliage_Instance.glsl", "Foliage_Impostor.glsl" })
            EXPECT_EQ(Count(textOf(shader), "o_EntityID = instances[0].EntityID;"), 1u) << shader << " leaves the entity ID undefined";
    }

    // texture() takes its mip level from the UVs of a quad's four lanes. A lane that a
    // discard already ended has none, so a sample after the first discard reads an
    // undefined level along the box's edge: Mesa on Radeon drew a one-pixel line there.
    TEST(DecalReceiverFacing, EveryDecalShaderSamplesBeforeItsFirstDiscard)
    {
        for (const std::string_view shader : { "Decal.glsl", "Decal_GBuffer.glsl", "Decal_GBuffer_Emissive.glsl", "Decal_GBuffer_Normal.glsl",
                                               "Decal_GBuffer_RMA.glsl", "Decal_OIT.glsl" })
        {
            const fs::path path = FindShader(shader);
            ASSERT_FALSE(path.empty()) << shader;
            const std::string text = ReadText(path);
            const sizet fragment = text.find("#type fragment");
            ASSERT_NE(fragment, std::string::npos) << shader;
            const std::string_view stage = std::string_view(text).substr(fragment);
            const sizet firstDiscard = stage.find("discard;");
            ASSERT_NE(firstDiscard, std::string_view::npos) << shader;
            // The scene depth and the decal's own map.
            EXPECT_EQ(Count(stage, "= texture("), 2u) << shader;
            EXPECT_EQ(Count(stage.substr(0, firstDiscard), "= texture("), 2u) << shader << " samples after a discard";
            EXPECT_EQ(Count(stage, "decalUV)"), 1u) << shader << " must sample its map once, with implicit derivatives";
        }
    }
} // namespace OloEngine::Tests
