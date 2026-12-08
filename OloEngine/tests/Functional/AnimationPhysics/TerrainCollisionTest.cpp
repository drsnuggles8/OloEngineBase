#include "OloEnginePCH.h"

// OLO_TEST_LAYER: Functional
// =============================================================================
// TerrainCollisionTest — Functional Test.
//
// Cross-subsystem seam under test:
//   Terrain (TerrainComponent / TerrainData CPU height field) × Physics3D
//   (Jolt HeightFieldShape static body + dynamic rigidbodies + scene raycasts)
//   driven by the real Scene::OnPhysics3DStart / OnUpdateRuntime path.
//
//   Before issue #428 terrain had NO collision: bodies fell straight through it,
//   raycasts missed it. These tests pin the new wiring — a TerrainComponent with
//   m_CollisionEnabled produces a static Jolt height-field body that:
//     (a) holds a dropped dynamic body up at the terrain surface (flat & sloped),
//     (b) follows the terrain shape (rest height tracks the local surface), and
//     (c) is hit by scene raycasts, resolving back to the terrain entity.
//
// Headless: the collision body is built from CPU heights generated GPU-free
// (TerrainGenerator::GenerateHeightField — the same field the render path's
// GenerateHeightmap uploads), so no GL context is needed. See docs/testing.md §7.
// =============================================================================

#include "Functional/FunctionalTest.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/TerrainGround.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainGenerator.h"
#include "OloEngine/Physics3D/JoltScene.h"
#include "OloEngine/Physics3D/JoltBody.h"
#include "OloEngine/Physics3D/SceneQueries.h"
#include "TestTempDir.h"

#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <vector>

using namespace OloEngine;
using namespace OloEngine::Functional;

namespace
{
    // Procedural terrain parameters shared by the component setup and the
    // expected-surface reconstruction below — keep the two in lock-step.
    // Resolution is deliberately ODD (65) to exercise the height-field's
    // even-padding path; worldSize / (resolution-1) = 1.0 keeps the grid->world
    // mapping exact and easy to reason about.
    constexpr u32 kProcResolution = 65;
    constexpr f32 kProcWorldSize = 64.0f;
    constexpr f32 kProcHeightScale = 4.0f;
    constexpr i32 kProcSeed = 1337;
    constexpr u32 kProcOctaves = 4;
    constexpr f32 kProcFrequency = 3.0f;
    constexpr f32 kProcLacunarity = 2.0f;
    constexpr f32 kProcPersistence = 0.5f;

    TerrainGenerator::HeightParams MakeProcParams()
    {
        TerrainGenerator::HeightParams params;
        params.Resolution = kProcResolution;
        params.Seed = kProcSeed;
        params.Octaves = kProcOctaves;
        params.Frequency = kProcFrequency;
        params.Lacunarity = kProcLacunarity;
        params.Persistence = kProcPersistence;
        // Mirror every field BuildTerrainCollisionBody copies off the component so the
        // reconstructed field can't silently drift from the one the body was built
        // from. The test terrain authors neither, so these stay at the component's
        // defaults (identity shaping, no erosion) — set explicitly to keep it that way.
        params.Shaping = TerrainHeightShaping{};
        params.ErosionIterations = 0;
        return params;
    }

    // Bilinear sample of a normalized [0,1] row-major height field — mirrors
    // TerrainData::GetHeightAt so the test's expectation matches the field the
    // collision shape was built from.
    f32 SampleHeight01(const TArray<f32>& heights, u32 resolution, f32 nx, f32 nz)
    {
        nx = std::clamp(nx, 0.0f, 1.0f);
        nz = std::clamp(nz, 0.0f, 1.0f);
        const f32 fx = nx * static_cast<f32>(resolution - 1);
        const f32 fz = nz * static_cast<f32>(resolution - 1);
        const u32 x0 = static_cast<u32>(fx);
        const u32 z0 = static_cast<u32>(fz);
        const u32 x1 = std::min(x0 + 1, resolution - 1);
        const u32 z1 = std::min(z0 + 1, resolution - 1);
        const f32 tx = fx - static_cast<f32>(x0);
        const f32 tz = fz - static_cast<f32>(z0);
        const f32 h00 = heights[static_cast<sizet>(z0) * resolution + x0];
        const f32 h10 = heights[static_cast<sizet>(z0) * resolution + x1];
        const f32 h01 = heights[static_cast<sizet>(z1) * resolution + x0];
        const f32 h11 = heights[static_cast<sizet>(z1) * resolution + x1];
        const f32 a = h00 + tx * (h10 - h00);
        const f32 b = h01 + tx * (h11 - h01);
        return a + tz * (b - a);
    }
} // namespace

// ─────────────────────────────────────────────────────────────────────────────
// Flat terrain, translated up via its TransformComponent. Proves the height-field
// body exists, holds a body up (no fall-through), AND that the entity transform
// translation is applied to the collision surface.
// ─────────────────────────────────────────────────────────────────────────────
class TerrainCollisionFlatTest : public FunctionalTest
{
  protected:
    void BuildScene() override
    {
        // Flat terrain (no procedural, no heightmap) sitting at world Y = 10.
        m_Terrain = GetScene().CreateEntity("Terrain");
        m_Terrain.GetComponent<TransformComponent>().Translation = { 0.0f, kTerrainY, 0.0f };
        auto& terrain = m_Terrain.AddComponent<TerrainComponent>();
        terrain.m_ProceduralEnabled = false;
        terrain.m_HeightmapPath.clear();
        terrain.m_CollisionEnabled = true;
        // Flat collision spans local [0, WorldSize] in X/Z (256 default), so the
        // ball's XZ must land inside that footprint.

        // Dynamic sphere dropped from above the surface.
        m_Ball = GetScene().CreateEntity("Ball");
        m_Ball.GetComponent<TransformComponent>().Translation = { 128.0f, kTerrainY + 6.0f, 128.0f };
        auto& body = m_Ball.AddComponent<Rigidbody3DComponent>();
        body.m_Type = BodyType3D::Dynamic;
        body.m_Mass = 1.0f;
        body.m_LinearDrag = 0.0f;
        auto& col = m_Ball.AddComponent<SphereCollider3DComponent>();
        col.m_Radius = kRadius;

        EnablePhysics3D();
    }

    static constexpr f32 kTerrainY = 10.0f;
    static constexpr f32 kRadius = 0.5f;

    Entity m_Terrain;
    Entity m_Ball;
};

TEST_F(TerrainCollisionFlatTest, DynamicBodyRestsOnFlatTerrainSurface)
{
    const auto BallY = [this]
    { return m_Ball.GetComponent<TransformComponent>().Translation.y; };

    ASSERT_GT(BallY(), kTerrainY + 2.0f) << "ball should start well above the terrain";

    // Settle on the static surface (5 s of fixed-step sim is ample).
    TickFor(5.0f);

    const auto& pos = m_Ball.GetComponent<TransformComponent>().Translation;
    EXPECT_TRUE(std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z))
        << "ball transform contains NaN/Inf";
    // Did NOT fall through: a missing collider would have let it drop far below 10.
    EXPECT_GT(pos.y, kTerrainY - 0.5f) << "ball fell through the terrain; y=" << pos.y;
    // Rests exactly one radius above the flat surface (constant field ⇒ no slope /
    // quantization error to budget for).
    EXPECT_NEAR(pos.y, kTerrainY + kRadius, 0.1f)
        << "ball did not settle on the flat terrain surface; y=" << pos.y;
}

TEST_F(TerrainCollisionFlatTest, MovingSupportWakesASleepingBody)
{
    TickFor(5.0f);
    auto ball = GetScene().GetPhysicsScene()->GetBody(m_Ball);
    ASSERT_TRUE(ball);
    ball->Deactivate();
    ASSERT_TRUE(ball->IsSleeping());
    const float resting = ball->GetPosition().y;
    m_Terrain.GetComponent<TransformComponent>().Translation.y -= 3.0f;
    TickFor(0.5f);
    EXPECT_LT(ball->GetPosition().y, resting - 0.5f);
}

class TerrainWithoutPhysicsTest : public FunctionalTest
{
  protected:
    void BuildScene() override
    {
        auto terrain = GetScene().CreateEntity("Terrain in a render-only scene");
        terrain.AddComponent<TerrainComponent>().m_CollisionEnabled = true;
        m_TerrainID = terrain.GetUUID();
    }

    UUID m_TerrainID{ 0 };
};

TEST_F(TerrainWithoutPhysicsTest, GameplayTickLeavesTerrainCollisionUnbuilt)
{
    ASSERT_FALSE(GetScene().GetPhysicsScene()->IsInitialized());
    RunFrames(1);
    EXPECT_FALSE(GetScene().GetPhysicsScene()->HasTerrainBody(m_TerrainID));
}

TEST_F(TerrainWithoutPhysicsTest, EnablingCollisionBeforeFirstTickBuildsTheBody)
{
    Entity entity = GetScene().GetEntityByUUID(m_TerrainID);
    auto& terrain = entity.GetComponent<TerrainComponent>();
    terrain.m_CollisionEnabled = false;
    EnablePhysics3D();
    ASSERT_FALSE(GetScene().GetPhysicsScene()->HasTerrainBody(m_TerrainID));
    terrain.m_CollisionEnabled = true;
    RunFrames(1);
    EXPECT_TRUE(GetScene().GetPhysicsScene()->HasTerrainBody(m_TerrainID));
}

TEST_F(TerrainWithoutPhysicsTest, MissingHeightDataIsRetriedWhenItBecomesAvailable)
{
    Entity entity = GetScene().GetEntityByUUID(m_TerrainID);
    auto& terrain = entity.GetComponent<TerrainComponent>();
    terrain.m_HeightmapPath = Tests::TempFile("missing-height.png").generic_string();
    EnablePhysics3D();
    ASSERT_FALSE(GetScene().GetPhysicsScene()->HasTerrainBody(m_TerrainID));
    terrain.m_HeightmapPath.clear(); // flat CPU height field is now available
    RunFrames(61);
    EXPECT_TRUE(GetScene().GetPhysicsScene()->HasTerrainBody(m_TerrainID));
}

class TerrainCollisionHierarchyTest : public FunctionalTest
{
  protected:
    void BuildScene() override
    {
        m_Rig = GetScene().CreateEntity("Carrier");
        m_Child = GetScene().CreateEntity("TerrainChild");
        m_Child.SetParent(m_Rig);
        m_Child.GetComponent<TransformComponent>().Translation = kLocalOffset;
        m_Root = GetScene().CreateEntity("TerrainRoot");

        // A known ramp. Both the bilinear CPU sampler and the Jolt triangles
        // interpolate this linear surface exactly (up to Jolt quantization).
        constexpr u32 resolution = 33;
        TArray<f32> heights;
        for (u32 z = 0; z < resolution; ++z)
            for (u32 x = 0; x < resolution; ++x)
                heights.Add(static_cast<f32>(x) / (resolution - 1u));
        auto data = TerrainData::FromCPUHeights(resolution, std::move(heights));
        for (Entity entity : { m_Child, m_Root })
        {
            auto& terrain = entity.AddComponent<TerrainComponent>();
            terrain.m_WorldSizeX = terrain.m_WorldSizeZ = 32.0f;
            terrain.m_HeightScale = 8.0f;
            terrain.m_TerrainData = data;
            terrain.m_CollisionEnabled = true;
        }
        MoveTwins({ 90, 6, -60 }, 0.6f, { 1.5f, 2, 0.75f });
        EnablePhysics3D();
    }

    void MoveTwins(glm::vec3 translation, f32 yaw, glm::vec3 scale)
    {
        auto& rig = m_Rig.GetComponent<TransformComponent>();
        rig.Translation = translation;
        rig.SetRotationEuler({ 0, yaw, 0 });
        rig.Scale = scale;
        auto& root = m_Root.GetComponent<TransformComponent>();
        root.Translation = translation + rig.GetRotation() * (scale * kLocalOffset) + kTwinSeparation;
        root.SetRotation(rig.GetRotation());
        root.Scale = scale;
    }

    void CheckHeightAt(glm::vec3 probe, Entity expected)
    {
        RayCastInfo ray;
        ray.m_Origin = probe + glm::vec3(0, 50, 0);
        ray.m_Direction = { 0, -1, 0 };
        ray.m_MaxDistance = 100.0f;
        SceneQueryHit hit;
        ASSERT_TRUE(GetScene().GetPhysicsScene()->CastRay(ray, hit));
        EXPECT_EQ(hit.m_HitEntity, expected.GetUUID());
        EXPECT_NEAR(hit.m_Position.y, probe.y, 0.06f);
        const auto ground = SampleTerrainGroundHeight(GetScene(), probe.x, probe.z);
        ASSERT_TRUE(ground.has_value());
        EXPECT_NEAR(*ground, probe.y, 1e-4f);
    }

    glm::vec3 CheckTwins()
    {
        // x=24 lies 3/4 of the way up the 8 m ramp.
        const auto& root = m_Root.GetComponent<TransformComponent>();
        const glm::vec3 probe = root.Translation + root.GetRotation() * (root.Scale * glm::vec3(24, 6, 9));
        CheckHeightAt(probe, m_Root);
        CheckHeightAt(probe - kTwinSeparation, m_Child);
        return probe - kTwinSeparation;
    }

    static constexpr glm::vec3 kLocalOffset{ 4, 1, -2 };
    static constexpr glm::vec3 kTwinSeparation{ 400, 0, 0 };
    Entity m_Rig, m_Child, m_Root;
};

TEST_F(TerrainCollisionHierarchyTest, ShearedGridKeepsItsDrawnRampUnderVerticalRaycasts)
{
    // Turning the child inside a non-uniformly scaled parent shears its X/Z
    // grid. A rigid rotation plus three axis lengths cannot place this ramp.
    auto& local = m_Child.GetComponent<TransformComponent>();
    for (const f32 yaw : { 0.6f, -0.6f })
    {
        local.SetRotationEuler({ 0, yaw, 0 });
        TickFor(1.0f / 60.0f);
        const glm::mat4 world = GetScene().ComputeWorldTransform(m_Child);
        for (const glm::vec3 sample : { glm::vec3(3, 0.75f, 5), glm::vec3(25, 6.25f, 28) })
            CheckHeightAt(glm::vec3(world * glm::vec4(sample, 1.0f)), m_Child);
    }
}

TEST_F(TerrainCollisionHierarchyTest, ShearedAndMirroredCellsUseTheHeightfieldDiagonal)
{
    TArray<f32> heights;
    constexpr u32 resolution = 33;
    heights.Init(0.0f, resolution * resolution);
    heights[resolution + 1] = 1.0f;
    m_Child.GetComponent<TerrainComponent>().m_TerrainData = TerrainData::FromCPUHeights(resolution, std::move(heights));
    m_Child.GetComponent<TransformComponent>().SetRotationEuler({ 0, 0.45f, 0 });

    for (const f32 xScale : { 1.5f, -1.5f })
    {
        m_Rig.GetComponent<TransformComponent>().Scale.x = xScale;
        TickFor(1.0f / 60.0f);
        const glm::mat4 world = GetScene().ComputeWorldTransform(m_Child);
        const glm::vec3 expected(world * glm::vec4(0.25f, 2.0f, 0.75f, 1));
        RayCastInfo ray;
        ray.m_Origin = expected + glm::vec3(0, 30, 0);
        ray.m_Direction = { 0, -1, 0 };
        ray.m_MaxDistance = 60.0f;
        SceneQueryHit hit;
        ASSERT_TRUE(GetScene().GetPhysicsScene()->CastRay(ray, hit));
        EXPECT_EQ(hit.m_HitEntity, m_Child.GetUUID());
        EXPECT_NEAR(hit.m_Position.y, expected.y, 0.06f) << xScale;
    }
}

TEST_F(TerrainCollisionHierarchyTest, SlopingHeightfieldFollowsItsRotatedAndRescaledCarrier)
{
    const glm::vec3 old = CheckTwins();
    MoveTwins({ -110, 12, 85 }, -0.8f, { 1.5f, 2, 0.75f });
    TickFor(1.0f / 60.0f);
    CheckTwins();

    RayCastInfo ray;
    ray.m_Origin = old + glm::vec3(0, 50, 0);
    ray.m_Direction = { 0, -1, 0 };
    ray.m_MaxDistance = 100.0f;
    SceneQueryHit hit;
    EXPECT_FALSE(GetScene().GetPhysicsScene()->CastRay(ray, hit));
    MoveTwins({ -110, 12, 85 }, -0.8f, { 2, 3, 1 });
    TickFor(1.0f / 60.0f);
    CheckTwins();
}

// ─────────────────────────────────────────────────────────────────────────────
// Procedural terrain. Proves the collision surface FOLLOWS the height field
// (rest height tracks the local terrain surface) and that raycasts hit it.
// ─────────────────────────────────────────────────────────────────────────────
class TerrainCollisionProceduralTest : public FunctionalTest
{
  protected:
    void BuildScene() override
    {
        m_Terrain = GetScene().CreateEntity("Terrain");
        // Terrain at the world origin, identity scale/rotation: local == world.
        auto& terrain = m_Terrain.AddComponent<TerrainComponent>();
        terrain.m_ProceduralEnabled = true;
        terrain.m_HeightmapPath.clear();
        terrain.m_CollisionEnabled = true;
        terrain.m_WorldSizeX = kProcWorldSize;
        terrain.m_WorldSizeZ = kProcWorldSize;
        terrain.m_HeightScale = kProcHeightScale;
        terrain.m_ProceduralResolution = kProcResolution;
        terrain.m_ProceduralSeed = kProcSeed;
        terrain.m_ProceduralOctaves = kProcOctaves;
        terrain.m_ProceduralFrequency = kProcFrequency;
        terrain.m_ProceduralLacunarity = kProcLacunarity;
        terrain.m_ProceduralPersistence = kProcPersistence;

        // Dynamic sphere dropped over the terrain centre (well above the [0,scale]
        // height band).
        m_Ball = GetScene().CreateEntity("Ball");
        m_Ball.GetComponent<TransformComponent>().Translation = { kBallX, kProcHeightScale + 8.0f, kBallZ };
        auto& body = m_Ball.AddComponent<Rigidbody3DComponent>();
        body.m_Type = BodyType3D::Dynamic;
        body.m_Mass = 1.0f;
        body.m_LinearDrag = 0.0f;
        auto& col = m_Ball.AddComponent<SphereCollider3DComponent>();
        col.m_Radius = kRadius;

        // Reconstruct the exact CPU field the collision body was built from.
        TerrainGenerator::GenerateHeightField(m_Heights, MakeProcParams());

        EnablePhysics3D();
    }

    // World-space terrain surface Y at a world XZ (terrain at origin, identity xform).
    f32 ExpectedSurfaceY(f32 worldX, f32 worldZ) const
    {
        const f32 nx = worldX / kProcWorldSize;
        const f32 nz = worldZ / kProcWorldSize;
        return SampleHeight01(m_Heights, kProcResolution, nx, nz) * kProcHeightScale;
    }

    static constexpr f32 kRadius = 0.5f;
    static constexpr f32 kBallX = 32.0f;
    static constexpr f32 kBallZ = 32.0f;

    Entity m_Terrain;
    Entity m_Ball;
    TArray<f32> m_Heights;
};

TEST_F(TerrainCollisionProceduralTest, DynamicBodyRestsOnProceduralSurface)
{
    ASSERT_FALSE(m_Heights.IsEmpty()) << "height field reconstruction failed";

    const auto BallPos = [this]
    { return m_Ball.GetComponent<TransformComponent>().Translation; };
    ASSERT_GT(BallPos().y, kProcHeightScale + 2.0f) << "ball should start above the terrain band";

    TickFor(5.0f);

    const auto pos = BallPos();
    EXPECT_TRUE(std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z))
        << "ball transform contains NaN/Inf";

    // Sample the surface at the ball's FINAL XZ (it may have rolled slightly on a
    // slope) and assert the ball rests one radius above it. Tolerance budgets for
    // sphere-on-slope contact offset, Jolt height quantization, and bilinear-vs-
    // triangle interpolation across a cell — all small on this gentle field.
    const f32 surfaceY = ExpectedSurfaceY(pos.x, pos.z);
    EXPECT_GT(pos.y, surfaceY - 0.25f) << "ball penetrated the terrain; y=" << pos.y << " surface=" << surfaceY;
    EXPECT_NEAR(pos.y, surfaceY + kRadius, 0.75f)
        << "ball did not settle on the procedural surface; y=" << pos.y << " surface=" << surfaceY;
}

TEST_F(TerrainCollisionProceduralTest, RaycastHitsTerrainSurface)
{
    ASSERT_FALSE(m_Heights.IsEmpty()) << "height field reconstruction failed";

    auto* joltScene = GetScene().GetPhysicsScene();
    ASSERT_NE(joltScene, nullptr) << "scene has no JoltScene after EnablePhysics3D";

    // Cast straight down at a corner away from the falling ball, so only the
    // terrain is in the ray's path.
    constexpr f32 kProbeX = 16.0f;
    constexpr f32 kProbeZ = 16.0f;
    RayCastInfo ray;
    ray.m_Origin = { kProbeX, kProcHeightScale + 50.0f, kProbeZ };
    ray.m_Direction = { 0.0f, -1.0f, 0.0f };
    ray.m_MaxDistance = 100.0f;

    SceneQueryHit hit;
    const bool didHit = joltScene->CastRay(ray, hit);

    ASSERT_TRUE(didHit && hit.HasHit()) << "ray straight down missed the terrain";
    EXPECT_EQ(hit.m_HitEntity, m_Terrain.GetUUID()) << "raycast resolved to the wrong entity";
    EXPECT_TRUE(std::isfinite(hit.m_Position.y));

    const f32 surfaceY = ExpectedSurfaceY(kProbeX, kProbeZ);
    EXPECT_NEAR(hit.m_Position.y, surfaceY, 0.5f)
        << "ray hit the terrain at the wrong height; hit=" << hit.m_Position.y << " surface=" << surfaceY;
}

// The odd resolution (65) is padded to 66 samples for Jolt. The pad is a hole,
// not edge-replicated ground: a ray half a cell past the +X or +Z edge misses,
// while the same ray half a cell inside hits (#1732: a 1025² terrain gained a
// 9.8 m strip of invisible collision past its far edges).
TEST_F(TerrainCollisionProceduralTest, NoCollisionPastTheFarEdges)
{
    auto* joltScene = GetScene().GetPhysicsScene();
    ASSERT_NE(joltScene, nullptr);
    const auto castDown = [&](f32 x, f32 z)
    {
        RayCastInfo ray;
        ray.m_Origin = { x, kProcHeightScale + 50.0f, z };
        ray.m_Direction = { 0.0f, -1.0f, 0.0f };
        ray.m_MaxDistance = 100.0f;
        SceneQueryHit hit;
        return joltScene->CastRay(ray, hit) && hit.HasHit() && hit.m_HitEntity == m_Terrain.GetUUID();
    };
    EXPECT_TRUE(castDown(kProcWorldSize - 0.5f, 10.0f)) << "inside the +X edge";
    EXPECT_TRUE(castDown(10.0f, kProcWorldSize - 0.5f)) << "inside the +Z edge";
    EXPECT_FALSE(castDown(kProcWorldSize + 0.5f, 10.0f)) << "past the +X edge";
    EXPECT_FALSE(castDown(10.0f, kProcWorldSize + 0.5f)) << "past the +Z edge";
    EXPECT_FALSE(castDown(kProcWorldSize + 0.5f, kProcWorldSize + 0.5f)) << "past the far corner";
}

TEST_F(TerrainCollisionProceduralTest, DestroyingTerrainEntityRemovesCollision)
{
    auto* joltScene = GetScene().GetPhysicsScene();
    ASSERT_NE(joltScene, nullptr) << "scene has no JoltScene after EnablePhysics3D";

    constexpr f32 kProbeX = 16.0f;
    constexpr f32 kProbeZ = 16.0f;
    RayCastInfo ray;
    ray.m_Origin = { kProbeX, kProcHeightScale + 50.0f, kProbeZ };
    ray.m_Direction = { 0.0f, -1.0f, 0.0f };
    ray.m_MaxDistance = 100.0f;

    // Collision exists while the terrain entity does.
    SceneQueryHit before;
    ASSERT_TRUE(joltScene->CastRay(ray, before) && before.HasHit()) << "terrain collision missing before destroy";
    ASSERT_EQ(before.m_HitEntity, m_Terrain.GetUUID());

    // Destroying the terrain entity mid-runtime must tear down its raw static body
    // (it has no Rigidbody3DComponent, so only the new DestroyEntity hook covers it).
    GetScene().DestroyEntity(m_Terrain);

    SceneQueryHit after;
    const bool stillHits = joltScene->CastRay(ray, after);
    EXPECT_FALSE(stillHits && after.HasHit())
        << "terrain collision body leaked after the entity was destroyed";
}

// ─────────────────────────────────────────────────────────────────────────────
// A terrain that names a height-map FILE (issue #1721). Headless there is no
// render-built TerrainData, so the collision body is built from the file decoded
// on the CPU (TerrainData::DecodeHeightmapFile) — and from the file even when the
// component still carries ProceduralEnabled, because the file is what the render
// path draws such a terrain from. The procedural recipe here is the same one the
// fixture above collides with, whose surface is under 4 m; the file is a level
// 36 m. A body resting at 36 m is standing on the file.
// ─────────────────────────────────────────────────────────────────────────────
class TerrainCollisionHeightmapFileTest : public FunctionalTest
{
  protected:
    void BuildScene() override
    {
        const std::filesystem::path file = OloEngine::Tests::TempDir("terrain-collision-heightmap") / "level.png";
        const std::vector<u8> pixels(static_cast<sizet>(kFileResolution) * kFileResolution, kFileValue);
        // The write-side flip is process-wide and has no getter; state it.
        ::stbi_flip_vertically_on_write(0);
        ASSERT_NE(::stbi_write_png(file.string().c_str(), static_cast<int>(kFileResolution), static_cast<int>(kFileResolution), 1,
                                   pixels.data(), static_cast<int>(kFileResolution)),
                  0)
            << "could not write " << file.string();

        m_Terrain = GetScene().CreateEntity("Terrain");
        auto& terrain = m_Terrain.AddComponent<TerrainComponent>();
        terrain.m_HeightmapPath = file.generic_string();
        terrain.m_WorldSizeX = kProcWorldSize;
        terrain.m_WorldSizeZ = kProcWorldSize;
        terrain.m_HeightScale = kFileHeightScale;
        terrain.m_CollisionEnabled = true;
        // Left over from a terrain that used to be generated: must not win.
        terrain.m_ProceduralEnabled = true;
        terrain.m_ProceduralResolution = kProcResolution;
        terrain.m_ProceduralSeed = kProcSeed;
        terrain.m_ProceduralOctaves = kProcOctaves;
        terrain.m_ProceduralFrequency = kProcFrequency;
        terrain.m_ProceduralLacunarity = kProcLacunarity;
        terrain.m_ProceduralPersistence = kProcPersistence;

        m_Ball = GetScene().CreateEntity("Ball");
        m_Ball.GetComponent<TransformComponent>().Translation = { 32.0f, kFileSurface + 6.0f, 32.0f };
        auto& body = m_Ball.AddComponent<Rigidbody3DComponent>();
        body.m_Type = BodyType3D::Dynamic;
        body.m_Mass = 1.0f;
        body.m_LinearDrag = 0.0f;
        auto& col = m_Ball.AddComponent<SphereCollider3DComponent>();
        col.m_Radius = kRadius;

        EnablePhysics3D();
    }

    static constexpr u32 kFileResolution = 33;
    static constexpr u8 kFileValue = 230;
    static constexpr f32 kFileHeightScale = 40.0f;
    static constexpr f32 kFileSurface = static_cast<f32>(kFileValue) / 255.0f * kFileHeightScale; // 36.08 m
    static constexpr f32 kRadius = 0.5f;

    Entity m_Terrain;
    Entity m_Ball;
};

TEST_F(TerrainCollisionHeightmapFileTest, ABodyRestsOnTheFileEvenWhenTheProceduralFlagIsSet)
{
    // The recipe the component still carries puts a different ground under the
    // ball, so resting on the file's level cannot be the recipe's doing.
    TArray<f32> recipe;
    TerrainGenerator::GenerateHeightField(recipe, MakeProcParams());
    const f32 recipeSurface = SampleHeight01(recipe, kProcResolution, 0.5f, 0.5f) * kFileHeightScale;
    ASSERT_GT(std::abs(recipeSurface - kFileSurface), 2.0f)
        << "the procedural recipe's ground at the ball (" << recipeSurface << " m) is the file's level: pick another value";

    TickFor(5.0f);

    const auto& pos = m_Ball.GetComponent<TransformComponent>().Translation;
    ASSERT_TRUE(std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z)) << "ball transform contains NaN/Inf";
    EXPECT_NEAR(pos.y, kFileSurface + kRadius, 0.1f)
        << "the ball is not resting on the height map file's surface (a rest far below it is the procedural recipe's "
           "ground, or no collision at all); y="
        << pos.y;
}
