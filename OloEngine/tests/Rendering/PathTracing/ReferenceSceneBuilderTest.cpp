// OLO_TEST_LAYER: L1
// =============================================================================
// ReferenceSceneBuilderTest.cpp — the ECS -> ReferenceScene adapter, validated
// against a hand-built reference twin (issue #439).
//
// WHAT IS UNDER TEST
// ------------------
// ReferenceSceneBuilder promises that walking a live ECS Scene produces the
// SAME world the reference path tracer would have been handed by hand — same
// surfaces, same materials, same light model. The test therefore builds one
// room TWICE from a single table of boxes (the §4 "one description" rule from
// docs/agent-rules/reference-path-tracer.md):
//
//   * through the ECS: cube MeshComponents + a PointLightComponent, walked by
//     ReferenceSceneBuilder::AddScene, and
//   * by hand: ReferenceSceneFixtures::AddBox at the same coordinates with the
//     same albedos, plus a ReferenceLight packed the way Scene.cpp packs the
//     MultiLight UBO (AttenuationParams = (1, 0, m_Attenuation, m_Range)).
//
// Both worlds render LambertianDiffuseOnly so the comparison isolates the
// builder's geometry/material/light mirroring from any BRDF question; the
// physical quantity compared is PathTracer::EstimateIrradiance, not pixels.
//
// Also pinned: the builder's determinism contract (two walks of the same scene
// produce BIT-IDENTICAL traces — the path tracer's exact-hash gate depends on
// stable geometry and light ordering), the non-uniform-scale pre-transform
// path (an entity scaled (1,2,1) must exist in the built world at its scaled
// coordinates, since ReferenceScene::AddInstance would loudly reject that
// transform as an instance), and geometry sharing for uniform-scale instances.
//
// Headless — no GL. MeshPrimitives::CreateCube works with no graphics device
// (MeshSource::Build defers GPU buffers and keeps the CPU arrays, which is all
// the builder reads).
//
// Classification: L1 (pure CPU, headless).
// =============================================================================

#include "OloEnginePCH.h"

#include "PathTracing/ReferenceSceneFixtures.h"

#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/PathTracing/PathSampler.h"
#include "OloEngine/Renderer/PathTracing/PathTracer.h"
#include "OloEngine/Renderer/PathTracing/ReferenceScene.h"
#include "OloEngine/Renderer/PathTracing/ReferenceSceneBuilder.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <gtest/gtest.h>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    using namespace OloEngine::PathTracing;
    namespace Fixtures = OloEngine::Tests::PathTracingFixtures;

    namespace
    {
        // ---------------------------------------------------------------------
        // The room. ONE description, consumed by the ECS scene and the
        // hand-built reference twin alike — a hand-mirrored pair is how this
        // class of comparison goes quietly wrong (a wall half a unit off reads
        // as a stable, fictitious "builder bug").
        //
        // A PARTIAL room on purpose: floor + two walls, open elsewhere, so the
        // light field has real spatial structure (an enclosed symmetric room
        // makes every probe nearly equal and the ordering assertion vacuous).
        // Environment radiance is zero in BOTH worlds, so the openings agree.
        //
        // `Scale` is the full extent — a MeshComponent cube spans -0.5..0.5,
        // so world extent == scale (same convention as DDGIReferenceParityTest).
        // ---------------------------------------------------------------------
        struct BoxDesc
        {
            const char* Name;
            glm::vec3 Position;
            glm::vec3 Scale;
            glm::vec3 Albedo;
        };

        [[nodiscard]] const std::vector<BoxDesc>& RoomBoxes()
        {
            static const std::vector<BoxDesc> s_Boxes = {
                { "Floor", { 0.0f, 0.0f, 0.0f }, { 8.0f, 0.2f, 8.0f }, { 0.55f, 0.55f, 0.55f } },
                { "Left Wall", { -4.0f, 2.0f, 0.0f }, { 0.2f, 4.0f, 8.0f }, { 0.6f, 0.1f, 0.1f } },
                { "Back Wall", { 0.0f, 2.0f, -4.0f }, { 8.0f, 4.0f, 0.2f }, { 0.55f, 0.55f, 0.55f } },
            };
            return s_Boxes;
        }

        // The single point light, described once for both worlds. Off-centre so
        // the three probe points below receive clearly different irradiance.
        constexpr glm::vec3 kLightPosition{ 1.5f, 3.0f, 1.0f };
        constexpr glm::vec3 kLightColor{ 1.0f, 0.95f, 0.9f };
        constexpr f32 kLightIntensity = 12.0f;
        constexpr f32 kLightRange = 14.0f;
        constexpr f32 kLightAttenuation = 1.0f;

        constexpr f32 kRoughness = 0.9f; // mirrored into the MaterialComponents below

        // Interior probe points (all with a +Y normal), chosen well clear of
        // every surface. Light distances: A = |(1.5,1.8,1)| = 2.55, B =
        // |(4.5,1.8,1)| = 4.95, C = |(1,2.4,1.5)| = 3.00 — all inside the
        // 14-unit range, and far enough apart that the reference ranks them
        // decisively (the ordering assertion skips <15% ties anyway).
        [[nodiscard]] const std::vector<glm::vec3>& ProbePoints()
        {
            static const std::vector<glm::vec3> s_Points = {
                { 0.0f, 1.2f, 0.0f },
                { -3.0f, 1.2f, 0.0f },
                { 2.5f, 0.6f, 2.5f },
            };
            return s_Points;
        }

        // ---------------------------------------------------------------------
        // World builders.
        // ---------------------------------------------------------------------

        [[nodiscard]] Ref<Scene> BuildEcsRoom()
        {
            auto scene = Ref<Scene>::Create();

            for (const BoxDesc& box : RoomBoxes())
            {
                Entity entity = scene->CreateEntity(box.Name);
                auto& transform = entity.GetComponent<TransformComponent>();
                transform.Translation = box.Position;
                transform.Scale = box.Scale;

                auto& mesh = entity.AddComponent<MeshComponent>();
                mesh.m_Primitive = MeshPrimitive::Cube;
                if (Ref<Mesh> cube = MeshPrimitives::CreateCube())
                    mesh.m_MeshSource = cube->GetMeshSource();

                auto& material = entity.AddComponent<MaterialComponent>();
                material.m_Material.SetBaseColorFactor(glm::vec4(box.Albedo, 1.0f));
                material.m_Material.SetMetallicFactor(0.0f);
                material.m_Material.SetRoughnessFactor(kRoughness);
            }

            {
                Entity lightEntity = scene->CreateEntity("Point Light");
                lightEntity.GetComponent<TransformComponent>().Translation = kLightPosition;
                auto& pointLight = lightEntity.AddComponent<PointLightComponent>();
                pointLight.m_Color = kLightColor;
                pointLight.m_Intensity = kLightIntensity;
                pointLight.m_Range = kLightRange;
                pointLight.m_Attenuation = kLightAttenuation;
            }

            return scene;
        }

        // The builder-made twin. Lambertian on this side AND the hand side, so
        // the comparison isolates the builder's TRANSPORT inputs (geometry,
        // materials, lights) rather than folding in a BRDF question.
        [[nodiscard]] ReferenceScene BuildViaBuilder(Scene& scene)
        {
            ReferenceSceneBuilder builder;
            builder.AddScene(scene, {});

            ReferenceSceneBuildOptions options;
            options.EnvironmentRadiance = glm::vec3(0.0f);
            options.LambertianDiffuseOnly = true;
            return builder.Build(options);
        }

        // The hand-built twin, ReferenceSceneFixtures-style, from the SAME
        // table of boxes.
        [[nodiscard]] ReferenceScene BuildByHand()
        {
            ReferenceScene scene;

            for (const BoxDesc& box : RoomBoxes())
            {
                ReferenceMaterial material;
                material.BaseColor = box.Albedo;
                material.Metallic = 0.0f;
                material.Roughness = kRoughness;
                material.LambertianDiffuseOnly = true;
                const u32 materialIndex = scene.AddMaterial(material);

                Fixtures::AddBox(scene, box.Position - box.Scale * 0.5f, box.Position + box.Scale * 0.5f,
                                 materialIndex);
            }

            ReferenceLight light;
            light.Type = ReferenceLightType::Point;
            light.Position = kLightPosition;
            light.Color = kLightColor;
            light.Intensity = kLightIntensity;
            // Scene.cpp packs a point light as (1, 0, m_Attenuation, m_Range);
            // ReferenceBRDF::CalculateAttenuation is the port of the shader
            // function that consumes it. The builder must produce exactly this
            // packing, or the comparison would measure a falloff-convention
            // difference and call it a builder bug.
            light.AttenuationParams = glm::vec4(1.0f, 0.0f, kLightAttenuation, kLightRange);
            scene.AddLight(light);

            scene.Build();
            return scene;
        }

        [[nodiscard]] f32 MeanChannel(const glm::vec3& v)
        {
            return (v.x + v.y + v.z) / 3.0f;
        }

        // Shared trace settings — small on purpose (this whole file's tracing
        // budget is under ~1k paths of <= 3 surface interactions; ~65 s is the
        // cost of the whole PathTracing set under MSVC Debug, and this file
        // must stay a rounding error inside it).
        [[nodiscard]] PathTracerSettings ParitySettings()
        {
            PathTracerSettings settings;
            settings.SamplesPerPixel = 96;
            // Direct + two bounces: with 0.55-0.6 albedos the remaining series
            // tail is ~0.55^3 = 17% of the bounce term, identical in both
            // worlds — the comparison needs the two worlds to agree, not the
            // series to converge.
            settings.MaxBounces = 3;
            settings.RussianRouletteStartBounce = 0; // 0 disables RR: less noise at these depths
            settings.EnableNextEventEstimation = true;
            return settings;
        }
    } // namespace

    // =========================================================================
    // 1. The builder twin transports like the hand twin.
    // =========================================================================
    TEST(ReferenceSceneBuilderTest, BuilderTwinMatchesHandBuiltTwinTransport)
    {
        auto ecsScene = BuildEcsRoom();
        ReferenceScene built = BuildViaBuilder(*ecsScene);
        ReferenceScene handmade = BuildByHand();

        ASSERT_TRUE(built.IsBuilt());
        ASSERT_TRUE(handmade.IsBuilt());
        // 3 boxes and 1 light survived the walk (structure first, so a failure
        // below is attributable).
        ASSERT_EQ(built.GetLights().size(), 1u);
        ASSERT_FALSE(built.GetInstances().empty());

        const PathTracerSettings settings = ParitySettings();

        std::vector<f32> builtMeans;
        std::vector<f32> handMeans;
        for (sizet i = 0; i < ProbePoints().size(); ++i)
        {
            const glm::vec3& point = ProbePoints()[i];
            // Same seed on both sides: PathSampler is a pure function of
            // (seed, sample index, dimension), so both worlds integrate the
            // SAME hemisphere directions and the estimates are strongly
            // correlated — which is what makes a +-10% band meaningful at
            // only 96 samples.
            const u32 seed = MakePixelSeed(static_cast<u32>(i), 0u, 0x439u);

            const glm::vec3 builtE =
                PathTracer::EstimateIrradiance(built, point, glm::vec3(0.0f, 1.0f, 0.0f), settings, seed);
            const glm::vec3 handE =
                PathTracer::EstimateIrradiance(handmade, point, glm::vec3(0.0f, 1.0f, 0.0f), settings, seed);

            const f32 builtMean = MeanChannel(builtE);
            const f32 handMean = MeanChannel(handE);

            // The hand twin must actually light this point, or the ratio below
            // is 0/0 and the test measures nothing.
            ASSERT_GT(handMean, 1e-4f) << "hand-built twin is dark at probe " << i
                                       << " — the fixture, not the builder, is broken";
            ASSERT_GT(builtMean, 1e-4f)
                << "builder twin is dark at probe " << i << " where the hand twin is lit — geometry or "
                << "light was dropped by the walk";

            // MAGNITUDE. The two worlds hold geometrically identical surfaces
            // (12-triangle cube slabs vs 6-quad boxes on the same planes),
            // identical factor materials and an identically-packed light, so
            // the residual is Monte Carlo noise plus float-order differences
            // from the differing instance transforms (the builder's boxes go
            // through a TRS instance transform; the hand twin bakes world
            // coordinates under identity instances). Band per the task spec.
            const f32 ratio = builtMean / handMean;
            EXPECT_GT(ratio, 0.9f) << "probe " << i << ": builder twin is " << ratio
                                   << "x the hand-built twin — too dark (built " << builtMean << ", hand "
                                   << handMean << ")";
            EXPECT_LT(ratio, 1.11f) << "probe " << i << ": builder twin is " << ratio
                                    << "x the hand-built twin — too bright (built " << builtMean << ", hand "
                                    << handMean << ")";

            builtMeans.push_back(builtMean);
            handMeans.push_back(handMean);
        }

        // FIELD SHAPE. Magnitude can be off by a constant and still be useful;
        // the SPATIAL ORDERING cannot — a global scale error passes the band
        // above but cannot pass this (the field-shape assertion from
        // docs/agent-rules/reference-path-tracer.md §4). Ties (<15%) are
        // skipped: asserting an ordering the reference itself calls a tie is a
        // coin flip.
        for (sizet a = 0; a < handMeans.size(); ++a)
        {
            for (sizet b = a + 1; b < handMeans.size(); ++b)
            {
                const f32 relativeGap =
                    std::abs(handMeans[a] - handMeans[b]) / std::max(handMeans[a], handMeans[b]);
                if (relativeGap < 0.15f)
                    continue;

                const bool handOrder = handMeans[a] > handMeans[b];
                const bool builtOrder = builtMeans[a] > builtMeans[b];
                EXPECT_EQ(handOrder, builtOrder)
                    << "probes " << a << " and " << b << " rank differently: hand " << handMeans[a] << " vs "
                    << handMeans[b] << ", built " << builtMeans[a] << " vs " << builtMeans[b]
                    << " — the builder twin's light field has a different spatial structure";
            }
        }
    }

    // =========================================================================
    // 2. Two builds of the same scene are BIT-IDENTICAL.
    //
    // The path tracer's determinism gate asserts exact hashes, which requires
    // the scene description itself to be byte-stable: geometry order, light
    // order, instance order all change the floating-point accumulation order.
    // AddScene sorts every gathered entity by UUID precisely so EnTT pool
    // packing order cannot leak into the result.
    // =========================================================================
    TEST(ReferenceSceneBuilderTest, TwoBuildsOfTheSameSceneTraceBitIdentically)
    {
        auto ecsScene = BuildEcsRoom();

        ReferenceScene first = BuildViaBuilder(*ecsScene);
        ReferenceScene second = BuildViaBuilder(*ecsScene);

        ASSERT_EQ(first.GetGeometryCount(), second.GetGeometryCount());
        ASSERT_EQ(first.GetInstances().size(), second.GetInstances().size());
        ASSERT_EQ(first.GetLights().size(), second.GetLights().size());

        PathTracerSettings settings;
        settings.SamplesPerPixel = 32;
        settings.MaxBounces = 2;
        settings.RussianRouletteStartBounce = 0;
        settings.EnableNextEventEstimation = true;

        for (sizet i = 0; i < 2; ++i)
        {
            const glm::vec3& point = ProbePoints()[i];
            const u32 seed = MakePixelSeed(static_cast<u32>(i), 1u, 0x439u);

            const glm::vec3 a =
                PathTracer::EstimateIrradiance(first, point, glm::vec3(0.0f, 1.0f, 0.0f), settings, seed);
            const glm::vec3 b =
                PathTracer::EstimateIrradiance(second, point, glm::vec3(0.0f, 1.0f, 0.0f), settings, seed);

            // EXPECT_EQ on floats is CORRECT here, deliberately violating the
            // usual "never == on floats" rule: the contract under test is
            // bit-identity (same scene + same seed => the same bits), not
            // numerical closeness. A tolerance would silently accept the
            // ordering instability this test exists to catch.
            EXPECT_EQ(a.x, b.x) << "probe " << i << ": two builds of the same scene diverge — ordering is unstable";
            EXPECT_EQ(a.y, b.y) << "probe " << i << ": two builds of the same scene diverge — ordering is unstable";
            EXPECT_EQ(a.z, b.z) << "probe " << i << ": two builds of the same scene diverge — ordering is unstable";
        }
    }

    // =========================================================================
    // 3. Non-uniform scale is PRE-TRANSFORMED, not dropped.
    //
    // ReferenceScene::AddInstance loudly rejects a (1, 2, 1)-scaled transform
    // (its TMax conversion needs a single scalar). The builder must therefore
    // bake such an entity's geometry to world space under an identity
    // instance — silently dropping it would leave a hole in the world that
    // reads as a transport bug in whatever comparison runs next.
    // =========================================================================
    TEST(ReferenceSceneBuilderTest, NonUniformScaleIsPreTransformedNotDropped)
    {
        auto scene = Ref<Scene>::Create();
        {
            Entity entity = scene->CreateEntity("Stretched");
            auto& transform = entity.GetComponent<TransformComponent>();
            transform.Translation = { 0.0f, 1.0f, 0.0f };
            transform.Scale = { 1.0f, 2.0f, 1.0f };

            auto& mesh = entity.AddComponent<MeshComponent>();
            mesh.m_Primitive = MeshPrimitive::Cube;
            if (Ref<Mesh> cube = MeshPrimitives::CreateCube())
                mesh.m_MeshSource = cube->GetMeshSource();
        }

        ReferenceSceneBuilder builder;
        builder.AddScene(*scene, {});
        ReferenceSceneBuildOptions options;
        ReferenceScene built = builder.Build(options);

        ASSERT_TRUE(built.IsBuilt());
        ASSERT_EQ(built.GetInstances().size(), 1u) << "the non-uniformly scaled entity was dropped";
        ASSERT_EQ(built.GetGeometryCount(), 1u);
        // Pre-transformed geometry rides an IDENTITY instance; UniformScale is
        // derived from the accepted transform, so 1.0 here is the signature of
        // the pre-transform path (a smuggled non-uniform transform could not
        // produce it).
        EXPECT_NEAR(built.GetInstances()[0].UniformScale, 1.0f, 1e-6f);

        // The unit cube spans -0.5..0.5 locally; scale (1, 2, 1) + translation
        // (0, 1, 0) => world box x,z in [-0.5, 0.5], y in [0, 2]. A ray from
        // (5, 1.8, 0) along -X meets the +X face plane x = 0.5 at t = 4.5,
        // hitting (0.5, 1.8, 0) — a point INSIDE the scaled face (y <= 2) but
        // OUTSIDE the unscaled cube (whose top would sit at y = 1.5), so this
        // single ray distinguishes "pre-transformed correctly" from both
        // "dropped" and "added without the scale".
        const Ray ray(glm::vec3(5.0f, 1.8f, 0.0f), glm::vec3(-1.0f, 0.0f, 0.0f));
        SurfaceInteraction hit;
        ASSERT_TRUE(built.Intersect(ray, hit))
            << "no surface where the scaled +X face should be — the scale was not baked in";
        EXPECT_NEAR(hit.Distance, 4.5f, 1e-3f);
        EXPECT_NEAR(hit.Position.x, 0.5f, 1e-3f);
        EXPECT_NEAR(hit.Position.y, 1.8f, 1e-3f);
        // +X face normal under the inverse-transpose of diag(1, 2, 1) is
        // still (1, 0, 0) after renormalization.
        EXPECT_GT(hit.GeometricNormal.x, 0.99f);
        EXPECT_GT(hit.ShadingNormal.x, 0.99f);

        // And the stretched TOP face: from (0, 5, 0) straight down, the first
        // surface is y = 2 (t = 3), not the unscaled cube's y = 1.5 (t = 3.5).
        const Ray downRay(glm::vec3(0.0f, 5.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f));
        SurfaceInteraction topHit;
        ASSERT_TRUE(built.Intersect(downRay, topHit));
        EXPECT_NEAR(topHit.Distance, 3.0f, 1e-3f);
        EXPECT_GT(topHit.GeometricNormal.y, 0.99f);
    }

    // A rotated child of a non-uniformly scaled parent can have three equally long
    // axes and still be no uniform scale: the axes are not at right angles.
    TEST(ReferenceSceneBuilderTest, AShearWithEqualAxesIsPreTransformed)
    {
        const glm::mat4 sheared = glm::scale(glm::mat4(1.0f), glm::vec3(1.0f, 1.0f, 8.0f)) *
                                  glm::rotate(glm::mat4(1.0f), std::acos(1.0f / std::sqrt(3.0f)),
                                              glm::normalize(glm::vec3(1.0f, -1.0f, 0.0f)));
        const f32 axis = glm::length(glm::vec3(sheared[0]));
        ASSERT_NEAR(glm::length(glm::vec3(sheared[1])), axis, 1e-5f);
        ASSERT_NEAR(glm::length(glm::vec3(sheared[2])), axis, 1e-5f);

        ReferenceSceneBuilder builder;
        ASSERT_TRUE(builder.AddMeshEntity(MeshPrimitives::CreateCube()->GetMeshSource(), sheared, nullptr));
        const ReferenceScene built = builder.Build(ReferenceSceneBuildOptions{});
        ASSERT_EQ(built.GetInstances().size(), 1u);
        EXPECT_NEAR(built.GetInstances()[0].UniformScale, 1.0f, 1e-6f) << "shared as an instance of scale " << axis;
    }

    // =========================================================================
    // 4. Uniform-scale entities SHARE geometry; the predicate and the
    //    zero-intensity light rule are honoured.
    // =========================================================================
    TEST(ReferenceSceneBuilderTest, UniformScaleInstancesShareGeometry)
    {
        auto scene = Ref<Scene>::Create();

        // ONE MeshSource, three entities — the cache key is (MeshSource,
        // submesh), so the two included entities must produce ONE geometry and
        // TWO instances.
        Ref<Mesh> cube = MeshPrimitives::CreateCube();
        ASSERT_TRUE(cube);
        Ref<MeshSource> sharedSource = cube->GetMeshSource();
        ASSERT_TRUE(sharedSource);

        const auto addCubeEntity = [&](const char* name, const glm::vec3& translation, f32 scale)
        {
            Entity entity = scene->CreateEntity(name);
            auto& transform = entity.GetComponent<TransformComponent>();
            transform.Translation = translation;
            transform.Scale = glm::vec3(scale);
            auto& mesh = entity.AddComponent<MeshComponent>();
            mesh.m_Primitive = MeshPrimitive::Cube;
            mesh.m_MeshSource = sharedSource;
        };
        addCubeEntity("Big", { -2.0f, 0.0f, 0.0f }, 2.0f);
        addCubeEntity("Small", { 2.0f, 0.0f, 0.0f }, 0.5f);
        addCubeEntity("Excluded", { 0.0f, 10.0f, 0.0f }, 1.0f);

        // A zero-intensity light contributes nothing in either world — the
        // builder skips it (the raster path would multiply everything it
        // touches by 0).
        {
            Entity lightEntity = scene->CreateEntity("Dead Light");
            lightEntity.GetComponent<TransformComponent>().Translation = { 0.0f, 3.0f, 0.0f };
            auto& pointLight = lightEntity.AddComponent<PointLightComponent>();
            pointLight.m_Intensity = 0.0f;
        }

        ReferenceSceneBuilder builder;
        builder.AddScene(*scene, [](Entity entity)
                         { return entity.GetName() != "Excluded"; });

        // Pending-state introspection: one shared geometry, two instances, no
        // lights.
        EXPECT_EQ(builder.GetPendingGeometryCount(), 1u)
            << "uniform-scale instances of one MeshSource must share ONE geometry";
        EXPECT_EQ(builder.GetPendingInstanceCount(), 2u) << "the predicate-excluded entity leaked in, or an "
                                                            "included entity was dropped";
        EXPECT_EQ(builder.GetPendingLightCount(), 0u) << "a zero-intensity light was not skipped";

        ReferenceSceneBuildOptions options;
        ReferenceScene built = builder.Build(options);
        EXPECT_TRUE(builder.IsConsumed());

        ASSERT_TRUE(built.IsBuilt());
        EXPECT_EQ(built.GetGeometryCount(), 1u);
        ASSERT_EQ(built.GetInstances().size(), 2u);
        EXPECT_TRUE(built.GetLights().empty());

        // Both instances hit at their own scale: "Big" spans y in [-1, 1] at
        // x = -2 (unit cube * 2), so a ray down from (-2, 5, 0) hits y = 1 at
        // t = 4; "Small" spans y in [-0.25, 0.25] at x = 2, so the same ray at
        // x = 2 hits y = 0.25 at t = 4.75.
        {
            SurfaceInteraction hit;
            ASSERT_TRUE(built.Intersect(Ray(glm::vec3(-2.0f, 5.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f)), hit));
            EXPECT_NEAR(hit.Distance, 4.0f, 1e-3f);
        }
        {
            SurfaceInteraction hit;
            ASSERT_TRUE(built.Intersect(Ray(glm::vec3(2.0f, 5.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f)), hit));
            EXPECT_NEAR(hit.Distance, 4.75f, 1e-3f);
        }
        // The excluded entity's spot is empty.
        {
            SurfaceInteraction hit;
            EXPECT_FALSE(built.Intersect(Ray(glm::vec3(0.0f, 15.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f)), hit))
                << "the predicate-excluded entity is present in the built world";
        }
    }

    // =========================================================================
    // 5. Non-finite LIGHTS are rejected at the Add* seams; finite lights
    //    still land.
    //
    // A single NaN in a light's position or intensity would poison every
    // texel the tracer touches — silently, because NaN propagates through the
    // whole estimate rather than crashing. The builder must skip such a light
    // (with a warning) and keep the finite ones.
    // =========================================================================
    TEST(ReferenceSceneBuilderTest, NonFiniteLightsAreSkippedFiniteLightsSurvive)
    {
        constexpr f32 kNaN = std::numeric_limits<f32>::quiet_NaN();

        auto scene = Ref<Scene>::Create();
        {
            Entity lightEntity = scene->CreateEntity("NaN Position Light");
            lightEntity.GetComponent<TransformComponent>().Translation = { kNaN, 3.0f, 0.0f };
            auto& pointLight = lightEntity.AddComponent<PointLightComponent>();
            pointLight.m_Intensity = 5.0f;
        }
        {
            Entity lightEntity = scene->CreateEntity("NaN Intensity Light");
            lightEntity.GetComponent<TransformComponent>().Translation = { 0.0f, 3.0f, 0.0f };
            auto& pointLight = lightEntity.AddComponent<PointLightComponent>();
            pointLight.m_Intensity = kNaN;
        }
        {
            Entity lightEntity = scene->CreateEntity("Finite Light");
            lightEntity.GetComponent<TransformComponent>().Translation = { 1.0f, 3.0f, 0.0f };
            auto& pointLight = lightEntity.AddComponent<PointLightComponent>();
            pointLight.m_Intensity = 5.0f;
        }

        ReferenceSceneBuilder builder;
        builder.AddScene(*scene, {});

        EXPECT_EQ(builder.GetPendingLightCount(), 1u)
            << "exactly the ONE finite light must survive — a NaN position or intensity light leaked in, "
               "or the finite light was dropped with them";

        ReferenceSceneBuildOptions options;
        ReferenceScene built = builder.Build(options);
        ASSERT_TRUE(built.IsBuilt());
        ASSERT_EQ(built.GetLights().size(), 1u);

        // The survivor is the FINITE light, not merely "some light": its
        // position is the finite entity's translation.
        const ReferenceLight& survivor = built.GetLights()[0];
        EXPECT_NEAR(survivor.Position.x, 1.0f, 1e-6f);
        EXPECT_NEAR(survivor.Position.y, 3.0f, 1e-6f);
        EXPECT_NEAR(survivor.Position.z, 0.0f, 1e-6f);
        EXPECT_NEAR(survivor.Intensity, 5.0f, 1e-6f);
    }

    // =========================================================================
    // 6. A mesh entity with a non-finite TRANSFORM is rejected; finite
    //    entities still land.
    //
    // A NaN translation makes every world-space vertex position NaN, which
    // poisons the BVH bounds and every ray query that touches them. The
    // builder must skip the entity (with a warning) rather than feed it to
    // the tracer.
    // =========================================================================
    TEST(ReferenceSceneBuilderTest, NonFiniteTransformMeshEntityIsSkipped)
    {
        constexpr f32 kNaN = std::numeric_limits<f32>::quiet_NaN();

        auto scene = Ref<Scene>::Create();

        Ref<Mesh> cube = MeshPrimitives::CreateCube();
        ASSERT_TRUE(cube);
        Ref<MeshSource> sharedSource = cube->GetMeshSource();
        ASSERT_TRUE(sharedSource);

        {
            Entity entity = scene->CreateEntity("NaN Transform");
            entity.GetComponent<TransformComponent>().Translation = { kNaN, 0.0f, 0.0f };
            auto& mesh = entity.AddComponent<MeshComponent>();
            mesh.m_Primitive = MeshPrimitive::Cube;
            mesh.m_MeshSource = sharedSource;
        }
        {
            Entity entity = scene->CreateEntity("Finite");
            entity.GetComponent<TransformComponent>().Translation = { 2.0f, 0.0f, 0.0f };
            auto& mesh = entity.AddComponent<MeshComponent>();
            mesh.m_Primitive = MeshPrimitive::Cube;
            mesh.m_MeshSource = sharedSource;
        }

        ReferenceSceneBuilder builder;
        builder.AddScene(*scene, {});

        EXPECT_EQ(builder.GetPendingInstanceCount(), 1u)
            << "exactly the ONE finite-transform entity must survive";
        EXPECT_EQ(builder.GetPendingGeometryCount(), 1u);

        ReferenceSceneBuildOptions options;
        ReferenceScene built = builder.Build(options);
        ASSERT_TRUE(built.IsBuilt());
        ASSERT_EQ(built.GetInstances().size(), 1u);

        // The survivor sits where the FINITE entity was authored: the unit
        // cube at (2, 0, 0) has its top face at y = 0.5, so a ray down from
        // (2, 5, 0) hits at t = 4.5.
        {
            SurfaceInteraction hit;
            ASSERT_TRUE(built.Intersect(Ray(glm::vec3(2.0f, 5.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f)), hit))
                << "the finite-transform entity is missing from the built world";
            EXPECT_NEAR(hit.Distance, 4.5f, 1e-3f);
        }
        // And nothing occupies the NaN entity's neighbourhood (the world
        // origin, where its finite components would have placed it).
        {
            SurfaceInteraction hit;
            EXPECT_FALSE(built.Intersect(Ray(glm::vec3(0.0f, 5.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f)), hit))
                << "the NaN-transform entity leaked into the built world";
        }
    }
    // -------------------------------------------------------------------------
    // The richer population (issue #869, ADR 0022): what the ADAPTER carries
    // across, and — just as load-bearing — what it does not carry unless asked.
    // -------------------------------------------------------------------------

    namespace
    {
        [[nodiscard]] std::shared_ptr<const ReferenceTexture> MakeOneTexel(u8 r, u8 g, u8 b)
        {
            const std::vector<u8> pixels{ r, g, b, 255u };
            return std::make_shared<const ReferenceTexture>(
                ReferenceTexture::FromRgba8(1, 1, std::span<const u8>(pixels), /*srgb=*/false));
        }

        // One cube entity with an override material.
        [[nodiscard]] Ref<Scene> MakeOneCubeScene(const Ref<Material>& material)
        {
            Ref<Scene> scene = Ref<Scene>::Create();
            Entity entity = scene->CreateEntity("Cube");
            Ref<Mesh> cube = MeshPrimitives::CreateCube();
            entity.AddComponent<MeshComponent>().m_MeshSource = cube->GetMeshSource();
            entity.AddComponent<MaterialComponent>().m_Material = *material;
            return scene;
        }
    } // namespace

    TEST(ReferenceSceneBuilderMaps, NoProviderLeavesEveryMaterialFactorOnly)
    {
        // The claim ADR 0022 rests on: a build that does not opt in emits the
        // pre-#869 world. Every raster-vs-reference parity fixture in the repo
        // is such a build, so if this fails they have all quietly changed
        // meaning.
        Ref<Material> material = Material::CreatePBR("Plain", glm::vec3(0.5f), 0.0f, 0.8f);
        Ref<Scene> scene = MakeOneCubeScene(material);

        ReferenceSceneBuilder builder;
        builder.AddScene(*scene, {});
        const ReferenceScene built = builder.Build(ReferenceSceneBuildOptions{});

        ASSERT_FALSE(built.GetMaterials().empty());
        for (const ReferenceMaterial& emitted : built.GetMaterials())
        {
            EXPECT_EQ(emitted.AlbedoMap, nullptr);
            EXPECT_EQ(emitted.MetallicRoughnessMap, nullptr);
            EXPECT_EQ(emitted.NormalMap, nullptr);
            EXPECT_EQ(emitted.EmissiveMap, nullptr);
        }
        EXPECT_FALSE(built.GetEnvironment().IsDirectional());
    }

    TEST(ReferenceSceneBuilderMaps, ProviderMapsReachTheEmittedMaterialAndAreSampledAtTheHit)
    {
        Ref<Material> material = Material::CreatePBR("Mapped", glm::vec3(1.0f), 0.0f, 0.8f);
        Ref<Scene> scene = MakeOneCubeScene(material);

        u32 providerCalls = 0;
        ReferenceSceneBuildOptions options;
        options.MaterialMapProvider = [&providerCalls](const Material&) -> ReferenceMaterialMaps
        {
            ++providerCalls;
            ReferenceMaterialMaps maps;
            maps.Albedo = MakeOneTexel(255, 0, 0);
            return maps;
        };

        ReferenceSceneBuilder builder;
        builder.AddScene(*scene, {});
        const ReferenceScene built = builder.Build(options);

        // Called once per DISTINCT material, not once per submesh: the builder
        // caches by pointer identity, and a provider that does a GPU readback
        // must not be asked twice for one image.
        EXPECT_EQ(static_cast<sizet>(providerCalls), built.GetMaterials().size());
        ASSERT_FALSE(built.GetMaterials().empty());
        ASSERT_NE(built.GetMaterials()[0].AlbedoMap, nullptr);

        // And it is actually consumed: the map multiplies the white factor, so
        // the material AS THE HIT SEES IT is red.
        SurfaceInteraction hit;
        ASSERT_TRUE(built.Intersect(Ray(glm::vec3(0.0f, 5.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f)), hit));
        const ReferenceMaterial resolved = built.ResolveMaterial(hit);
        EXPECT_NEAR(resolved.BaseColor.r, 1.0f, 1e-5f);
        EXPECT_NEAR(resolved.BaseColor.g, 0.0f, 1e-5f);
        EXPECT_NEAR(resolved.BaseColor.b, 0.0f, 1e-5f);
    }

    // An instance's colour multiplies the base colour the bake bounces off
    // that instance (issue #1691): AddLightmapReceivers hands each instance
    // receiver's tint to AddMeshEntity. Three cubes of ONE material side by
    // side, the outer two with the same tint.
    TEST(ReferenceSceneBuilderMaps, AnInstanceTintMultipliesTheBaseColourOfItsOwnInstanceOnly)
    {
        Ref<Material> material = Material::CreatePBR("Wall", glm::vec3(0.8f, 0.5f, 0.25f), 0.0f, 0.8f);
        Ref<Mesh> cube = MeshPrimitives::CreateCube();
        const glm::vec3 tint(0.5f, 1.0f, 0.1f);

        u32 providerCalls = 0;
        ReferenceSceneBuildOptions options;
        options.MaterialMapProvider = [&providerCalls](const Material&) -> ReferenceMaterialMaps
        {
            ++providerCalls;
            return {};
        };

        ReferenceSceneBuilder builder;
        const auto at = [](f32 x)
        { return glm::translate(glm::mat4(1.0f), glm::vec3(x, 0.0f, 0.0f)); };
        ASSERT_TRUE(builder.AddMeshEntity(cube->GetMeshSource(), at(-4.0f), material.Raw(), nullptr, tint));
        ASSERT_TRUE(builder.AddMeshEntity(cube->GetMeshSource(), at(0.0f), material.Raw()));
        ASSERT_TRUE(builder.AddMeshEntity(cube->GetMeshSource(), at(4.0f), material.Raw(), nullptr, tint));
        const ReferenceScene built = builder.Build(options);

        EXPECT_EQ(built.GetMaterials().size(), 2u) << "one entry per (material, tint); equal tints share one";
        EXPECT_EQ(providerCalls, 1u) << "one Material, so one provider call, however many tints it is drawn with";

        const auto baseColourUnder = [&built](f32 x)
        {
            SurfaceInteraction hit;
            EXPECT_TRUE(built.Intersect(Ray(glm::vec3(x, 5.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f)), hit));
            return built.ResolveMaterial(hit).BaseColor;
        };
        for (const f32 x : { -4.0f, 4.0f })
        {
            const glm::vec3 tinted = baseColourUnder(x);
            EXPECT_NEAR(tinted.r, 0.8f * 0.5f, 1e-5f) << "cube at x=" << x;
            EXPECT_NEAR(tinted.g, 0.5f * 1.0f, 1e-5f) << "cube at x=" << x;
            EXPECT_NEAR(tinted.b, 0.25f * 0.1f, 1e-5f) << "cube at x=" << x;
        }
        const glm::vec3 plain = baseColourUnder(0.0f);
        EXPECT_NEAR(plain.r, 0.8f, 1e-5f) << "the untinted cube of the same material took its neighbour's tint";
        EXPECT_NEAR(plain.g, 0.5f, 1e-5f);
        EXPECT_NEAR(plain.b, 0.25f, 1e-5f);
    }

    TEST(ReferenceSceneBuilderMaps, AlphaMaskAndNormalScaleAreMirroredFromTheMaterial)
    {
        // A cut-out material traced as SOLID is not "less bounce than
        // reality" — it is a wrong occluder that casts a shadow the raster
        // path does not.
        Ref<Material> material = Material::CreatePBR("Foliage", glm::vec3(1.0f), 0.0f, 0.8f);
        material->SetAlphaMode(AlphaMode::Mask);
        material->SetAlphaCutoff(0.25f);
        material->SetNormalScale(0.5f);
        Ref<Scene> scene = MakeOneCubeScene(material);

        ReferenceSceneBuilder builder;
        builder.AddScene(*scene, {});
        const ReferenceScene built = builder.Build(ReferenceSceneBuildOptions{});

        ASSERT_FALSE(built.GetMaterials().empty());
        EXPECT_TRUE(built.GetMaterials()[0].AlphaMask);
        EXPECT_FLOAT_EQ(built.GetMaterials()[0].AlphaCutoff, 0.25f);
        EXPECT_FLOAT_EQ(built.GetMaterials()[0].NormalScale, 0.5f);
        // With no albedo map the cutoff sees BaseAlpha alone, which is 1.0 for
        // every opaque import — so opting out of maps still traces a solid
        // surface and nothing regressed for the scenes that do.
        EXPECT_FLOAT_EQ(built.GetMaterials()[0].BaseAlpha, 1.0f);
    }

    TEST(ReferenceSceneBuilderMaps, EnvironmentCubemapIsInstalledAndAMalformedOneFallsBackLoudly)
    {
        Ref<Material> material = Material::CreatePBR("Plain", glm::vec3(0.5f), 0.0f, 0.8f);

        {
            Ref<Scene> scene = MakeOneCubeScene(material);
            ReferenceSceneBuilder builder;
            builder.AddScene(*scene, {});
            ReferenceSceneBuildOptions options;
            options.EnvironmentRadiance = glm::vec3(0.25f);
            options.EnvironmentCubemap = std::make_shared<const ReferenceEnvironmentCubemap>(
                ReferenceEnvironmentCubemap::Constant(glm::vec3(2.0f)));
            options.EnvironmentIntensity = 3.0f;
            const ReferenceScene built = builder.Build(options);

            EXPECT_TRUE(built.GetEnvironment().IsDirectional());
            // The cubemap OVERRIDES the uniform radiance rather than adding to
            // it, and Intensity scales the winner.
            EXPECT_TRUE(Math::BitwiseEqual(built.GetEnvironment().Evaluate(glm::vec3(0.0f, 1.0f, 0.0f)),
                                           glm::vec3(6.0f)));
        }

        {
            // An empty cubemap would trace as "there IS a sky and it is
            // black", which is a silent fidelity loss dressed up as a result.
            // It must fall back to the uniform radiance instead.
            Ref<Scene> scene = MakeOneCubeScene(material);
            ReferenceSceneBuilder builder;
            builder.AddScene(*scene, {});
            ReferenceSceneBuildOptions options;
            options.EnvironmentRadiance = glm::vec3(0.25f);
            options.EnvironmentCubemap = std::make_shared<const ReferenceEnvironmentCubemap>();
            const ReferenceScene built = builder.Build(options);

            EXPECT_FALSE(built.GetEnvironment().IsDirectional());
            EXPECT_TRUE(Math::BitwiseEqual(built.GetEnvironment().Evaluate(glm::vec3(0.0f, 1.0f, 0.0f)),
                                           glm::vec3(0.25f)));
        }

        {
            // Same rule for a nonsense intensity.
            Ref<Scene> scene = MakeOneCubeScene(material);
            ReferenceSceneBuilder builder;
            builder.AddScene(*scene, {});
            ReferenceSceneBuildOptions options;
            options.EnvironmentRadiance = glm::vec3(0.25f);
            options.EnvironmentIntensity = std::numeric_limits<f32>::quiet_NaN();
            const ReferenceScene built = builder.Build(options);
            EXPECT_TRUE(Math::BitwiseEqual(built.GetEnvironment().Evaluate(glm::vec3(0.0f, 1.0f, 0.0f)),
                                           glm::vec3(0.25f)));
        }
    }
    TEST(ReferenceSceneOwnership, StableOwnersSurviveIndexGrowthAndSceneMoves)
    {
        std::weak_ptr<const ReferenceTexture> textureLifetime;
        {
            ReferenceScene scene;
            ReferenceMaterial material;
            material.AlbedoMap = std::make_shared<ReferenceTexture>();
            textureLifetime = material.AlbedoMap;
            scene.AddMaterial(material);
            material.AlbedoMap.reset();
            scene.AddQuadGeometry({ 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 });
            const auto* firstMaterial = &scene.GetMaterial(0);
            const auto* firstGeometry = &scene.GetGeometry(0);
            for (u32 i = 0; i < 128; ++i)
            {
                scene.AddMaterial({});
                scene.AddQuadGeometry({ 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 });
            }
            ReferenceScene moved = std::move(scene);
            ReferenceScene assigned;
            assigned = std::move(moved);
            EXPECT_EQ(&assigned.GetMaterial(0), firstMaterial);
            EXPECT_EQ(&assigned.GetGeometry(0), firstGeometry);
            EXPECT_EQ(assigned.GetMaterials().size(), 129u);
            EXPECT_EQ(assigned.GetGeometry(0).GetTriangleCount(), 2u);
            EXPECT_FALSE(textureLifetime.expired());
        }
        EXPECT_TRUE(textureLifetime.expired());
    }
} // namespace OloEngine::Tests
