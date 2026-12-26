// OLO_TEST_LAYER: unit
// The play-and-film tool's CPU half (issue #2161): what a plan may say, where the
// camera is at a step, and what a camera counts as being inside of. The tool runs
// themselves are in FilmTest.cpp.

#include "OloEnginePCH.h"

#include "Film.h"

#include "../../TestTempDir.h"

#include "OloEngine/Animation/AnimatedMeshComponents.h"
#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"
#include "OloEngine/Terrain/TerrainData.h"

#include <gtest/gtest.h>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace OloEngine::Tests::Film
{
    namespace
    {
        Json Minimal()
        {
            return Json::parse(R"({
                "schema_version": 1, "id": "test", "input": { "scene": "Scenes/X.olo" }, "pictures": 3,
                "camera": { "path": [ { "position": [0, 10, 0] } ] }
            })");
        }

        // What the parser says about a plan it must refuse; "" when it accepted it.
        std::string Refusal(const std::function<void(Json&)>& change)
        {
            auto document = Minimal();
            change(document);
            try
            {
                (void)ParsePlan(document);
            }
            catch (const std::invalid_argument& error)
            {
                return error.what();
            }
            return {};
        }

        ::testing::AssertionResult Says(const std::string& text, std::string_view part)
        {
            if (text.find(part) != std::string::npos)
                return ::testing::AssertionSuccess();
            return ::testing::AssertionFailure() << "'" << text << "' does not say '" << part << "'";
        }

        bool Near(const glm::vec3& a, const glm::vec3& b, f32 tolerance = 1.0e-3f)
        {
            return glm::distance(a, b) <= tolerance;
        }

        constexpr f32 kExtent = 256.0f;

        // A flat 50 m high field with one layer of trees, all on the CPU.
        Entity AddForest(Scene& scene, const std::string& mesh)
        {
            Entity terrain = scene.CreateEntity("Hill");
            auto& surface = terrain.AddComponent<TerrainComponent>();
            surface.m_WorldSizeX = surface.m_WorldSizeZ = kExtent;
            surface.m_HeightScale = 100.0f;
            TArray<f32> heights;
            heights.Init(0.5f, 33 * 33);
            surface.m_TerrainData = TerrainData::FromCPUHeights(33, std::move(heights));
            FoliageLayer trees;
            trees.Name = "Spruce";
            trees.MeshPath = FString(mesh);
            trees.Density = 0.004f;
            trees.MinHeight = trees.MaxHeight = 20.0f;
            trees.MinScale = trees.MaxScale = 1.0f;
            terrain.AddComponent<FoliageComponent>().m_Layers.Add(trees);
            return terrain;
        }

        // A cone: as wide as 0.4 of its height at the base, a point at the top.
        std::filesystem::path WriteCone()
        {
            constexpr int kSides = 16;
            const auto file = TempFile("cone.obj");
            std::ofstream out(file);
            for (int ring = 0; ring < 16; ++ring)
                for (int side = 0; side < kSides; ++side)
                {
                    const f64 angle = 2.0 * glm::pi<f64>() * side / kSides;
                    const f64 radius = 0.4 * (16 - ring) / 16.0;
                    out << "v " << radius * std::cos(angle) << ' ' << ring / 16.0 << ' ' << radius * std::sin(angle) << '\n';
                }
            out << "v 0 1 0\n";
            const auto at = [](int ring, int side)
            { return 1 + ring * kSides + side % kSides; };
            for (int ring = 0; ring < 15; ++ring)
                for (int side = 0; side < kSides; ++side)
                {
                    out << "f " << at(ring, side) << ' ' << at(ring + 1, side) << ' ' << at(ring, side + 1) << '\n';
                    out << "f " << at(ring, side + 1) << ' ' << at(ring + 1, side) << ' ' << at(ring + 1, side + 1) << '\n';
                }
            for (int side = 0; side < kSides; ++side)
                out << "f " << at(15, side) << ' ' << 1 + 16 * kSides << ' ' << at(15, side + 1) << '\n';
            return file;
        }

        // A slab in metres, as a scanned rock is: 10 long, 2 deep, from 2 below its root to 3 above.
        std::filesystem::path WriteSlab()
        {
            const auto file = TempFile("slab.obj");
            std::ofstream out(file);
            for (const int y : { -2, 3 })
                for (const int z : { -1, 1 })
                    for (const int x : { -5, 5 })
                        out << "v " << x << ' ' << y << ' ' << z << '\n';
            out << "f 1 2 4\nf 1 4 3\nf 5 7 8\nf 5 8 6\nf 1 5 6\nf 1 6 2\nf 3 4 8\nf 3 8 7\nf 1 3 7\nf 1 7 5\nf 2 6 8\nf 2 8 4\n";
            return file;
        }
    } // namespace

    TEST(FilmPlan, RefusesWhatItWouldOtherwiseFilmWrongAndNamesTheField)
    {
        EXPECT_EQ(Refusal([](Json&) {}), "");
        EXPECT_TRUE(Says(Refusal([](Json& d)
                                 { d["steps_per_pictures"] = 4; }),
                         "unknown key 'steps_per_pictures'"));
        EXPECT_TRUE(Says(Refusal([](Json& d)
                                 { d["camera"]["path"][0]["yawn"] = 4; }),
                         "camera.path[0]"));
        EXPECT_TRUE(Says(Refusal([](Json& d)
                                 { d["schema_version"] = 2; }),
                         "schema_version"));
        EXPECT_TRUE(Says(Refusal([](Json& d)
                                 { d["pictures"] = 0; }),
                         "pictures"));
        EXPECT_TRUE(Says(Refusal([](Json& d)
                                 { d["input"]["trace"] = "a.json"; }),
                         "exactly one of"));
        EXPECT_TRUE(Says(Refusal([](Json& d)
                                 { d["input"] = { { "save", "a.olosave" } }; }),
                         "project"));
        EXPECT_TRUE(Says(Refusal([](Json& d)
                                 { d["project"] = "P.oloproj"; d["input"] = { { "fixture", "a.json" } }; }),
                         "configuration"));
        EXPECT_TRUE(Says(Refusal([](Json& d)
                                 { d["picture"] = { { "path", "Forward" }, { "msaa", 4 } }; }),
                         "msaa"));
        EXPECT_TRUE(Says(Refusal([](Json& d)
                                 { d["picture"] = { { "quality", "Best" } }; }),
                         "quality"));
        EXPECT_TRUE(Says(Refusal([](Json& d)
                                 { d["camera"]["zoom"] = { { "target", { 0, 0, 0 } }, { "from", 1 }, { "to", 2 } }; }),
                         "exactly one of"));
        EXPECT_TRUE(Says(Refusal([](Json& d)
                                 { d["camera"]["path"][0]["look_at"] = { 0, 0, 0 }; d["camera"]["path"][0]["yaw"] = 1; }),
                         "both look_at"));
        EXPECT_TRUE(Says(Refusal([](Json& d)
                                 { d["camera"]["path"].push_back({ { "at", 0 }, { "position", { 0, 0, 0 } } }); }),
                         "later than"));
        EXPECT_TRUE(Says(Refusal([](Json& d)
                                 { d["id"] = "../out"; }),
                         "id"));
        // A picture without the interface (#2183) hides all of it, so naming some is a mistake.
        EXPECT_EQ(Refusal([](Json& d)
                          { d["interface"] = false; }),
                  "");
        EXPECT_TRUE(Says(Refusal([](Json& d)
                                 { d["interface"] = false; d["hide"] = { "Kestrel HUD" }; }),
                         "hide"));
        EXPECT_TRUE(Says(Refusal([](Json& d)
                                 { d["interface"] = "off"; }),
                         "interface"));
    }

    TEST(FilmPlan, PicturesAreStepsApartAndTheLastStepIsThePictureThatEndsTheFilm)
    {
        auto document = Minimal();
        document["pictures"] = 24;
        document["steps_per_picture"] = 15;
        EXPECT_EQ(ParsePlan(document).TotalSteps(), 23u * 15u + 1u);
        document["pictures"] = 1;
        EXPECT_EQ(ParsePlan(document).TotalSteps(), 1u);
        for (const auto& wrong : { Json(-1), Json(2.5), Json("3") })
            EXPECT_TRUE(Says(Refusal([&wrong](Json& d)
                                     { d["pictures"] = wrong; }),
                             "whole number"));
    }

    TEST(FilmCamera, LooksWhereTheEditorCameraWithTheSameAnglesLooks)
    {
        for (const glm::vec3 at : { glm::vec3(10, 0, 0), glm::vec3(-3, 5, -20), glm::vec3(4, -9, 7) })
        {
            const auto pose = LookingAt(glm::vec3(0.0f), at);
            EditorCamera camera(45.0f, 1.0f, 0.1f, 100.0f);
            camera.SetPose(pose.Position, glm::radians(pose.YawDegrees), glm::radians(pose.PitchDegrees));
            EXPECT_TRUE(Near(camera.GetForwardDirection(), glm::normalize(at)));
        }
    }

    TEST(FilmCamera, TravelsBetweenKeysTurnsTheShortWayAndCuts)
    {
        CameraPlan plan;
        plan.Move = std::vector<CameraKey>{
            { .At = 0.0f, .Position = { { 0, 0, 0 } }, .YawDegrees = 350.0f },
            { .At = 0.5f, .Position = { { 100, 0, 0 } }, .YawDegrees = 10.0f },
            { .At = 0.75f, .Position = { { 0, 50, 0 } }, .Cut = true },
        };
        const auto quarter = PoseAt(plan, 0.25f, {});
        EXPECT_TRUE(Near(quarter.Position, { 50, 0, 0 }));
        EXPECT_NEAR(std::remainder(quarter.YawDegrees, 360.0f), 0.0f, 1.0e-3f);
        EXPECT_TRUE(Near(PoseAt(plan, 0.74f, {}).Position, { 100, 0, 0 })) << "a cut holds the key before it";
        EXPECT_TRUE(Near(PoseAt(plan, 0.75f, {}).Position, { 0, 50, 0 }));
        EXPECT_TRUE(Near(PoseAt(plan, 1.0f, {}).Position, { 0, 50, 0 }));
    }

    TEST(FilmCamera, AZoomChangesDistanceByOneFactorAndKeepsLookingAtItsTarget)
    {
        CameraPlan plan;
        const glm::vec3 target{ 5, 600, -7 };
        plan.Move = CameraZoom{ .Target = { target }, .FromMetres = 500.0f, .ToMetres = 6000.0f, .YawDegrees = { 20, 60 }, .PitchDegrees = { 15, 60 } };
        EXPECT_NEAR(glm::distance(PoseAt(plan, 0.0f, {}).Position, target), 500.0f, 0.1f);
        EXPECT_NEAR(glm::distance(PoseAt(plan, 0.5f, {}).Position, target), std::sqrt(500.0f * 6000.0f), 1.0f);
        EXPECT_NEAR(glm::distance(PoseAt(plan, 1.0f, {}).Position, target), 6000.0f, 1.0f);
        for (const f32 t : { 0.0f, 0.3f, 1.0f })
        {
            const auto pose = PoseAt(plan, t, {});
            const auto towards = LookingAt(pose.Position, target);
            EXPECT_NEAR(towards.YawDegrees, pose.YawDegrees, 0.05f);
            EXPECT_NEAR(towards.PitchDegrees, pose.PitchDegrees, 0.05f);
            EXPECT_GT(pose.Position.y, target.y) << "a positive pitch looks down from above";
        }
    }

    TEST(FilmCamera, FliesAGamesOwnFlightThroughItsPlacesAndOverTheGround)
    {
        // The path a picture mode's flight takes (CameraPathTest has its properties).
        CameraPlan plan;
        plan.Move = CameraFlight{ .Places = { { .Position = { { 0, 5, 0 }, true }, .YawDegrees = 350.0f },
                                              { .Position = { { 200, 5, 0 }, true }, .YawDegrees = 10.0f },
                                              { .Position = { { 200, 40, 200 }, true }, .LookAt = Point{ { 0, 0, 0 } } } } };
        const auto hill = [](f32 x, f32) -> std::optional<f32>
        { return 100.0f + std::max(0.0f, 60.0f - std::abs(x - 100.0f)); };
        ResolveGroundPoints(plan, hill, 3.0f);
        EXPECT_TRUE(Near(PoseAt(plan, 0.0f, {}).Position, { 0, 105, 0 }));
        EXPECT_TRUE(Near(PoseAt(plan, 1.0f, {}).Position, { 200, 140, 200 }));
        for (i32 i = 0; i <= 200; ++i)
        {
            const auto pose = PoseAt(plan, static_cast<f32>(i) / 200.0f, {});
            EXPECT_GE(pose.Position.y, *hill(pose.Position.x, pose.Position.z) + 2.9f);
        }
    }

    TEST(FilmCamera, RidesOnOneInstanceAndSaysWhenItsTargetIsNotThere)
    {
        auto scene = Scene::Create();
        Entity chairs = scene->CreateEntity("Lift carriers");
        auto& group = chairs.AddComponent<InstancedMeshComponent>();
        for (const f32 x : { 1.0f, 2.0f })
        {
            InstanceData chair;
            chair.Transform = glm::translate(glm::mat4(1.0f), glm::vec3(x, 30.0f, 0.0f));
            group.Instances.Add(chair);
        }
        // Instances are in world space: the entity's own transform does not move them.
        chairs.GetComponent<TransformComponent>().Translation = { 100, 0, 0 };
        std::string reason;
        CameraFollow follow{ .Entity = "Lift carriers", .Instance = 1u };
        const auto target = FindTarget(*scene, follow, reason);
        ASSERT_TRUE(target) << reason;
        EXPECT_TRUE(Near(*target, { 2, 30, 0 }));

        follow.Instance = 2u;
        EXPECT_FALSE(FindTarget(*scene, follow, reason));
        EXPECT_TRUE(Says(reason, "which has 2"));
        follow.Entity = "Lift carrier";
        EXPECT_FALSE(FindTarget(*scene, follow, reason));
        EXPECT_TRUE(Says(reason, "did you mean 'Lift carriers'"));
    }

    TEST(FilmCamera, TakesNoEntitysIdWhenTheSceneAlreadyUsesTheFilmsOwn)
    {
        auto scene = Scene::Create();
        EXPECT_EQ(static_cast<u64>(FreeEntityId(*scene, 4242)), 4242u);
        const Entity guest = scene->CreateEntityWithUUID(UUID(4242), "Guest");
        const UUID free = FreeEntityId(*scene, 4242);
        EXPECT_NE(static_cast<u64>(free), 4242u);
        (void)scene->CreateEntityWithUUID(free, "Film Camera");
        EXPECT_EQ(scene->TryGetEntityWithUUID(UUID(4242)), guest);
    }

    TEST(FilmPicture, DrawsWhatTheSceneAuthoredExceptWhatThePlanSets)
    {
        auto scene = Scene::Create();
        PostProcessSettings authored;
        authored.Exposure = 1.2f;
        authored.AutoExposureEnabled = true;
        authored.VignetteEnabled = true;
        scene->SetPostProcessSettings(authored);

        Plan plan;
        RendererSettings renderer;
        PostProcessSettings post; // what the film before this one left
        post.Exposure = 7.0f;
        ShadowSettings shadows;
        ApplyPicture(plan, *scene, nullptr, renderer, post, shadows);
        EXPECT_NEAR(post.Exposure, 1.2f, 1.0e-6f);
        EXPECT_TRUE(post.AutoExposureEnabled);
        EXPECT_TRUE(post.VignetteEnabled);
        EXPECT_EQ(renderer.Path, plan.Path);

        QualityTieringSettings project = GetPresetSettings(QualityPreset::High);
        project.VignetteEnabled = false;
        plan.Exposure = 0.5f;
        ApplyPicture(plan, *scene, &project, renderer, post, shadows);
        EXPECT_NEAR(post.Exposure, 0.5f, 1.0e-6f);
        EXPECT_FALSE(post.AutoExposureEnabled) << "a fixed exposure turns the meter off";
        EXPECT_FALSE(post.VignetteEnabled) << "the quality tier lies over what the scene authored";
        EXPECT_EQ(shadows.Resolution, project.ShadowResolution);
    }

    TEST(FilmPicture, ARowDescribesTheFrameOfItsOwnPicture)
    {
        auto& profiler = RendererProfiler::GetInstance();
        struct ResetProfiler
        {
            ~ResetProfiler()
            {
                RendererProfiler::GetInstance().Reset();
            }
        } resetProfiler;
        profiler.Reset();
        const auto draw = [&profiler](u32 calls)
        {
            profiler.BeginFrame();
            profiler.IncrementCounter(RendererProfiler::MetricType::DrawCalls, calls);
            profiler.RecordCrowdMembers(calls * 10);
            profiler.EndFrame();
        };
        draw(7); // warm-up
        const u32 before = profiler.GetCurrentFrameNumber();
        Json row = Json::object();
        EXPECT_FALSE(ReadFrame(before, row)) << "no frame since";
        EXPECT_TRUE(row.empty());
        draw(3);
        ASSERT_TRUE(ReadFrame(before, row));
        EXPECT_EQ(row["frame"]["draw_calls"].get<u32>(), 3u);
        EXPECT_EQ(row["frame"]["crowd_members"].get<u32>(), 30u);
        EXPECT_TRUE(row["timing"].contains("cpu_ms"));
        // A second view of the same step (a picture in picture, drawn after the camera's).
        draw(5);
        ASSERT_TRUE(ReadFrame(before, row));
        EXPECT_EQ(row["frame"]["views"].get<u32>(), 2u);
        EXPECT_EQ(row["frame"]["draw_calls"].get<u32>(), 8u);
    }

    TEST(FilmClearance, FindsACameraInTheGroundInATreesCrownAndInAnObjectAndNowhereElse)
    {
        const auto cone = WriteCone();
        auto scene = Scene::Create();
        Entity terrain = AddForest(*scene, cone.string());
        auto& surface = terrain.GetComponent<TerrainComponent>();

        // The tree the renderer would draw, from the generator it uses.
        TArray<FoliagePlacement::Placement> trees;
        FoliagePlacement::GenerateLayer(terrain.GetComponent<FoliageComponent>().m_Layers[0], 0, surface.m_TerrainData->GetHeightData(), 33,
                                        FoliagePlacement::MaskSnapshot{}, kExtent, kExtent, 100.0f, trees);
        ASSERT_GT(trees.Num(), 10);
        // One inland with no neighbour's crown in reach, so "beside it" is free.
        const auto alone = std::ranges::find_if(trees, [&trees](const auto& tree)
                                                { const glm::vec3 at(tree.m_Row.PositionScale);
                                                  return std::min(at.x, at.z) > 40.0f && std::max(at.x, at.z) < kExtent - 40.0f && std::ranges::count_if(trees, [&tree](const auto& other)
                                                                               { return glm::distance(glm::vec3(tree.m_Row.PositionScale), glm::vec3(other.m_Row.PositionScale)) < 18.0f; }) == 1; });
        ASSERT_NE(alone, trees.end());
        const glm::vec3 root(alone->m_Row.PositionScale);

        Clearance clearance(*scene, 0.5f, {});
        const auto at = [&clearance](const glm::vec3& position)
        {
            const auto found = clearance.Check(position);
            return found.empty() ? std::string() : found.front();
        };
        EXPECT_TRUE(Says(at(root + glm::vec3(0, -5, 0)), "the ground (5.0 m deep)"));
        EXPECT_TRUE(Says(at(root + glm::vec3(0, 0.2f, 10)), "clearance"));
        EXPECT_TRUE(Says(at(root + glm::vec3(6.0f, 2, 0)), "a plant of layer 'Spruce'"));
        EXPECT_EQ(at(root + glm::vec3(6.0f, 15, 0)), "") << "the crown is a cone: narrow near its top";
        EXPECT_EQ(at(root + glm::vec3(0, 21, 0)), "") << "above the tree";
        EXPECT_TRUE(clearance.Notes().empty()) << clearance.Notes().front();

        // A clearing beside the tree leaves it: its crown reaches into the clearing.
        const std::array beside{ ForestCorridor{ { root.x + 5, root.z - 20 }, { root.x + 5, root.z + 20 }, 6.0f } };
        ASSERT_TRUE(surface.m_TerrainData->SetForestClearings(beside));
        EXPECT_TRUE(Says(at(root + glm::vec3(5.0f, 2, 0)), "a plant of layer 'Spruce'"));

        // A clearing takes the tree away without a new placement.
        const std::array cut{ ForestCorridor{ { root.x - 20, root.z }, { root.x + 20, root.z }, 30.0f } };
        ASSERT_TRUE(surface.m_TerrainData->SetForestClearings(cut));
        EXPECT_EQ(at(root + glm::vec3(6.0f, 2, 0)), "");
        // And a clearing given back (an undo) brings back a tree it had when the check began.
        {
            Clearance began(*scene, 0.5f, {});
            EXPECT_TRUE(began.Check(root + glm::vec3(6.0f, 2, 0)).empty());
            ASSERT_TRUE(surface.m_TerrainData->SetForestClearings({}));
            EXPECT_FALSE(began.Check(root + glm::vec3(6.0f, 2, 0)).empty());
            ASSERT_TRUE(surface.m_TerrainData->SetForestClearings(cut));
        }

        TArray<Vertex> corners;
        for (const f32 side : { -1.0f, 1.0f })
        {
            Vertex corner;
            corner.Position = glm::vec3(side);
            corners.Add(corner);
        }
        Entity hut = scene->CreateEntity("Hut");
        hut.GetComponent<TransformComponent>().Translation = { 128, 120, 128 };
        hut.GetComponent<TransformComponent>().Scale = glm::vec3(4.0f);
        auto mesh = Ref<MeshSource>::Create(std::move(corners), TArray<u32>{ 0, 1, 0 });
        Submesh whole;
        whole.m_IndexCount = 3;
        whole.m_VertexCount = 2;
        whole.m_BoundingBox = BoundingBox(glm::vec3(-1.0f), glm::vec3(1.0f));
        mesh->AddSubmesh(whole);
        hut.AddComponent<MeshComponent>(mesh);
        EXPECT_TRUE(Says(at({ 130, 122, 126 }), "the box of the object 'Hut'"));
        EXPECT_EQ(at({ 133, 122, 126 }), "");
        // An instance's box stands where the instance does, not offset by its entity's transform.
        Entity gondolas = scene->CreateEntity("Gondolas");
        gondolas.GetComponent<TransformComponent>().Translation = { 500, 0, 0 };
        auto& group = gondolas.AddComponent<InstancedMeshComponent>();
        group.MeshSource = mesh;
        InstanceData gondola;
        gondola.Transform = glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(140, 120, 140)), glm::vec3(2.0f));
        group.Instances.Add(gondola);
        EXPECT_TRUE(Says(at({ 141, 121, 141 }), "the box of the object 'Gondolas'"));
        EXPECT_EQ(at({ 641, 121, 141 }), "");
        Clearance allowed(*scene, 0.5f, { "Hut" });
        EXPECT_TRUE(allowed.Check({ 130, 122, 126 }).empty());
    }

    TEST(FilmClearance, ChecksTheGroundOfATerrainNoFrameHasBuiltYet)
    {
        const auto image = TempFile("heights.png");
        const std::vector<u8> grey(16 * 16, 128);
        ASSERT_NE(::stbi_write_png(image.string().c_str(), 16, 16, 1, grey.data(), 16), 0);

        auto scene = Scene::Create();
        Entity terrain = scene->CreateEntity("Hill");
        auto& surface = terrain.AddComponent<TerrainComponent>();
        surface.m_CollisionEnabled = false;
        surface.m_WorldSizeX = surface.m_WorldSizeZ = kExtent;
        surface.m_HeightScale = 100.0f;
        surface.m_HeightmapPath = image.generic_string();

        // Before: no height field, and the check says so instead of passing.
        Clearance unloaded(*scene, 0.5f, {});
        EXPECT_TRUE(unloaded.Check({ 100, 20, 100 }).empty());
        ASSERT_EQ(unloaded.Notes().size(), 1u);
        EXPECT_TRUE(Says(unloaded.Notes().front(), "the ground of 'Hill' and its plants were not checked"));

        LoadGround(*scene);
        ASSERT_TRUE(surface.m_TerrainData);
        Clearance clearance(*scene, 0.5f, {});
        const auto found = clearance.Check({ 100, 20, 100 }); // the surface is at 50.2 m
        ASSERT_EQ(found.size(), 1u);
        EXPECT_TRUE(Says(found.front(), "the ground (30.2 m deep)"));
        EXPECT_TRUE(clearance.Check({ 100, 60, 100 }).empty());
        EXPECT_TRUE(clearance.Notes().empty());
    }

    TEST(FilmClearance, AGoodTerrainDoesNotSpeakForOneItCannotRead)
    {
        auto scene = Scene::Create();
        AddForest(*scene, WriteCone().string());
        scene->CreateEntity("Valley").AddComponent<TerrainComponent>().m_StreamingEnabled = true;
        Entity ramp = AddForest(*scene, WriteCone().string());
        ramp.GetComponent<TagComponent>().Tag = "Ramp";
        ramp.GetComponent<TransformComponent>().SetRotationEuler({ glm::radians(-10.0f), 0.0f, 0.0f });
        Clearance clearance(*scene, 0.5f, {});
        (void)clearance.Check({ 128, 200, 128 }); // well above the one readable surface
        // Low enough to look for plants: those of the tilted terrain are not reported after the
        // note that says they were not checked.
        Entity hill = scene->FindEntityByName("Hill");
        hill.GetComponent<FoliageComponent>().m_Layers[0].Density = 0.0f; // every tree is the ramp's
        Clearance low(*scene, 0.5f, {});
        const auto& tilted = ramp.GetComponent<TerrainComponent>();
        TArray<FoliagePlacement::Placement> trees;
        FoliagePlacement::GenerateLayer(ramp.GetComponent<FoliageComponent>().m_Layers[0], 0, tilted.m_TerrainData->GetHeightData(), 33,
                                        FoliagePlacement::MaskSnapshot{}, kExtent, kExtent, 100.0f, trees);
        const glm::mat4 leaning = scene->ComputeWorldTransform(ramp);
        u32 reached = 0;
        for (const auto& tree : trees)
        {
            const glm::vec3 crown(leaning * glm::vec4(glm::vec3(tree.m_Row.PositionScale) + glm::vec3(0, 4, 0), 1.0f));
            if (crown.x < 0 || crown.x > kExtent || crown.z < 0 || crown.z > kExtent || crown.y < 51 || crown.y > 80)
                continue;
            ++reached;
            EXPECT_TRUE(low.Check(crown).empty());
        }
        EXPECT_GT(reached, 5u) << "or this looked at nothing";

        const auto& notes = clearance.Notes();
        EXPECT_EQ(notes.size(), 2u);
        for (const char* what : { "'Valley' and its plants were not checked", "'Ramp' and its plants were not checked: the terrain is tilted" })
            EXPECT_TRUE(std::ranges::any_of(notes, [what](const std::string& note)
                                            { return note.find(what) != std::string::npos; }))
                << what;
    }

    TEST(FilmClearance, APlantsShapeGrowsEvenlyBetweenTheHeightsItsMeshHas)
    {
        // A narrow foot, a wide top and nothing in between but the faces.
        const auto file = TempFile("funnel.obj");
        {
            std::ofstream out(file);
            for (const f32 half : { 0.1f, 0.5f })
                for (const auto& [x, z] : { std::pair{ -1, -1 }, std::pair{ 1, -1 }, std::pair{ 1, 1 }, std::pair{ -1, 1 } })
                    out << "v " << static_cast<f32>(x) * half << ' ' << (half > 0.3f ? 1 : 0) << ' ' << static_cast<f32>(z) * half << '\n';
            out << "f 1 2 3\nf 1 3 4\nf 5 7 6\nf 5 8 7\n";
            for (int side = 0; side < 4; ++side)
                out << "f " << 1 + side << ' ' << 5 + side << ' ' << 1 + (side + 1) % 4 << "\nf " << 1 + (side + 1) % 4 << ' ' << 5 + side << ' '
                    << 5 + (side + 1) % 4 << '\n';
        }
        const auto shape = ReadPlantShape(file);
        ASSERT_TRUE(shape);
        EXPECT_NEAR(shape->Low, 0.0f, 1.0e-5f);
        EXPECT_NEAR(shape->High, 1.0f, 1.0e-5f);
        EXPECT_FALSE(shape->Contains({ 0.25f, 0.1f, 0.0f }));
        EXPECT_TRUE(shape->Contains({ 0.25f, 0.5f, 0.0f }));
        EXPECT_FALSE(shape->Contains({ 0.4f, 0.5f, 0.0f }));
        EXPECT_TRUE(shape->Contains({ 0.4f, 0.9f, 0.0f }));
        EXPECT_FALSE(ReadPlantShape(TempFile("no-such-mesh.obj")));
    }

    TEST(FilmClearance, FindsTheTopOfATreeTallerThanAnyForest)
    {
        auto scene = Scene::Create();
        Entity terrain = AddForest(*scene, "tree.gltf"); // no such file: a cylinder, a quarter of its height wide
        auto& layer = terrain.GetComponent<FoliageComponent>().m_Layers[0];
        layer.MinHeight = layer.MaxHeight = 50.0f;
        layer.MinScale = layer.MaxScale = 2.0f;
        TArray<FoliagePlacement::Placement> trees;
        auto& surface = terrain.GetComponent<TerrainComponent>();
        FoliagePlacement::GenerateLayer(layer, 0, surface.m_TerrainData->GetHeightData(), 33, FoliagePlacement::MaskSnapshot{}, kExtent, kExtent, 100.0f, trees);
        ASSERT_GT(trees.Num(), 0);
        Clearance clearance(*scene, 0.5f, {});
        const auto found = clearance.Check(glm::vec3(trees[0].m_Row.PositionScale) + glm::vec3(1.0f, 85.0f, 0.0f));
        ASSERT_FALSE(found.empty()) << "85 m up in a 100 m tree";
        EXPECT_TRUE(Says(found.front(), "a plant of layer 'Spruce'"));
    }

    TEST(FilmClearance, SaysThatAStreamedTerrainWasNotChecked)
    {
        auto scene = Scene::Create();
        auto& surface = scene->CreateEntity("Valley").AddComponent<TerrainComponent>();
        surface.m_StreamingEnabled = true;
        LoadGround(*scene);
        Clearance clearance(*scene, 0.5f, {});
        EXPECT_TRUE(clearance.Check({ 0, -10, 0 }).empty());
        ASSERT_EQ(clearance.Notes().size(), 1u);
        EXPECT_TRUE(Says(clearance.Notes().front(), "the ground of 'Valley' and its plants were not checked"));
    }

    // KESTREL's rock faces are foliage: far larger than the one unit a tree's mesh is,
    // slabs and not round, and turned to the slope.
    TEST(FilmClearance, FindsASlabWhereItLiesAndNotInACircleRoundIt)
    {
        auto scene = Scene::Create();
        Entity terrain = AddForest(*scene, WriteSlab().string());
        auto& layer = terrain.GetComponent<FoliageComponent>().m_Layers[0];
        layer.Name = "Rock";
        layer.Density = 0.0008f;
        layer.MinHeight = layer.MaxHeight = 1.0f;
        layer.RandomRotation = true;
        TArray<FoliagePlacement::Placement> rocks;
        FoliagePlacement::GenerateLayer(layer, 0, terrain.GetComponent<TerrainComponent>().m_TerrainData->GetHeightData(), 33,
                                        FoliagePlacement::MaskSnapshot{}, kExtent, kExtent, 100.0f, rocks);
        Clearance clearance(*scene, 0.5f, {});
        u32 checked = 0;
        for (const auto& rock : rocks)
        {
            const glm::vec3 root(rock.m_Row.PositionScale);
            const bool alone = std::ranges::count_if(rocks, [&root](const auto& other)
                                                     { return glm::distance(root, glm::vec3(other.m_Row.PositionScale)) < 12.0f; }) == 1;
            if (!alone)
                continue;
            ++checked;
            // foliageInstanceRotation (FoliageInstanceGeometry.glsl).
            const f32 turn = rock.m_Row.RotationHeight.x;
            const glm::vec3 along(std::cos(turn), 0.0f, std::sin(turn));
            const glm::vec3 across(-std::sin(turn), 0.0f, std::cos(turn));
            const glm::vec3 up(0.0f, 2.0f, 0.0f);
            const auto inside = clearance.Check(root + 4.5f * along + up);
            ASSERT_EQ(inside.size(), 1u) << "turned by " << turn;
            EXPECT_TRUE(Says(inside.front(), "a plant of layer 'Rock' (5.0 m tall"));
            EXPECT_TRUE(clearance.Check(root + 4.5f * across + up).empty()) << "beside its flat side, turned by " << turn;
            EXPECT_TRUE(clearance.Check(root + 1.6f * up).empty()) << "above it";
        }
        EXPECT_GT(checked, 5u);
        EXPECT_TRUE(clearance.Notes().empty()) << clearance.Notes().front();
    }

    TEST(FilmClearance, SaysThatGrassWasNotCheckedOnlyToACameraInIt)
    {
        auto scene = Scene::Create();
        Entity terrain = AddForest(*scene, "grass.obj");
        auto& layer = terrain.GetComponent<FoliageComponent>().m_Layers[0];
        layer.CoverRadius = 30.0f;
        layer.MinHeight = layer.MaxHeight = 0.6f;
        Clearance clearance(*scene, 0.5f, {});
        EXPECT_TRUE(clearance.Check({ 128, 52, 128 }).empty());
        EXPECT_TRUE(clearance.Notes().empty());
        EXPECT_TRUE(clearance.Check({ 128, 50.7f, 128 }).empty());
        ASSERT_EQ(clearance.Notes().size(), 1u);
        EXPECT_TRUE(Says(clearance.Notes().front(), "ground cover"));
    }

    TEST(FilmClearance, SaysWhichPlantsItCouldOnlyCheckRoughly)
    {
        auto scene = Scene::Create();
        AddForest(*scene, "tree.gltf");
        Clearance clearance(*scene, 0.5f, {});
        (void)clearance.Check({ 10, 60, 10 });
        ASSERT_EQ(clearance.Notes().size(), 1u);
        EXPECT_TRUE(Says(clearance.Notes().front(), "checked as cylinders"));
    }
} // namespace OloEngine::Tests::Film
