#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Renderer/Shadow/ShadowAtlasBias.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/ShaderConstants.h"
#include "OloEngine/Renderer/Texture2DArray.h"
#include "OloEngine/Core/Ref.h"
#include "TestPaths.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

using namespace OloEngine; // NOLINT(google-build-using-namespace) — test file, brevity preferred

// =============================================================================
// Cascade Split Math Tests
// =============================================================================
// The practical split scheme: C_i = lerp(near*(far/near)^(i/N), near+(far-near)*i/N, lambda)
// ShadowMap::ComputeCSMCascades uses this internally. We replicate the formula
// to verify the expected properties.

class CascadeSplitTest : public ::testing::Test
{
  protected:
    // Replicates the practical split scheme from ShadowMap::ComputeCSMCascades
    static std::array<f32, 5> ComputeSplits(f32 nearPlane, f32 farPlane, f32 lambda, u32 cascades = 4)
    {
        std::array<f32, 5> splits{};
        splits[0] = nearPlane;
        for (u32 i = 1; i <= cascades; ++i)
        {
            const f32 p = static_cast<f32>(i) / static_cast<f32>(cascades);
            const f32 logSplit = nearPlane * std::pow(farPlane / nearPlane, p);
            const f32 uniformSplit = nearPlane + (farPlane - nearPlane) * p;
            splits[i] = lambda * logSplit + (1.0f - lambda) * uniformSplit;
        }
        return splits;
    }
};

TEST_F(CascadeSplitTest, MonotonicallyIncreasing)
{
    const auto splits = ComputeSplits(0.1f, 200.0f, 0.5f);
    for (u32 i = 0; i < 4; ++i)
    {
        EXPECT_LT(splits[i], splits[i + 1])
            << "Split " << i << " (" << splits[i] << ") should be less than split "
            << (i + 1) << " (" << splits[i + 1] << ")";
    }
}

TEST_F(CascadeSplitTest, CoversNearFarRange)
{
    constexpr f32 nearPlane = 0.1f;
    constexpr f32 farPlane = 200.0f;
    const auto splits = ComputeSplits(nearPlane, farPlane, 0.5f);

    EXPECT_FLOAT_EQ(splits[0], nearPlane);
    EXPECT_FLOAT_EQ(splits[4], farPlane);
}

TEST_F(CascadeSplitTest, LambdaZeroIsUniform)
{
    constexpr f32 nearPlane = 0.1f;
    constexpr f32 farPlane = 100.0f;
    const auto splits = ComputeSplits(nearPlane, farPlane, 0.0f);

    // With lambda=0, splits should be uniformly distributed
    const f32 step = (farPlane - nearPlane) / 4.0f;
    for (u32 i = 0; i <= 4; ++i)
    {
        EXPECT_NEAR(splits[i], nearPlane + step * static_cast<f32>(i), 1e-4f)
            << "Uniform split " << i << " mismatch";
    }
}

TEST_F(CascadeSplitTest, LambdaOneIsLogarithmic)
{
    constexpr f32 nearPlane = 1.0f; // Use nearPlane=1 to simplify log math
    constexpr f32 farPlane = 256.0f;
    const auto splits = ComputeSplits(nearPlane, farPlane, 1.0f);

    // With lambda=1, splits should follow: nearPlane * (farPlane/nearPlane)^(i/N)
    for (u32 i = 0; i <= 4; ++i)
    {
        const f32 p = static_cast<f32>(i) / 4.0f;
        const f32 expected = nearPlane * std::pow(farPlane / nearPlane, p);
        EXPECT_NEAR(splits[i], expected, 1e-3f)
            << "Logarithmic split " << i << " mismatch";
    }
}

TEST_F(CascadeSplitTest, ClampedMaxShadowDistance)
{
    // When maxShadowDistance < cameraFar, effective far is clamped
    constexpr f32 nearPlane = 0.1f;
    constexpr f32 cameraFar = 1000.0f;
    constexpr f32 maxShadow = 200.0f;
    const f32 effectiveFar = (cameraFar < maxShadow) ? cameraFar : maxShadow;

    const auto splits = ComputeSplits(nearPlane, effectiveFar, 0.5f);
    EXPECT_FLOAT_EQ(splits[4], maxShadow);
    EXPECT_LT(splits[4], cameraFar);
}

TEST_F(CascadeSplitTest, AllSplitsPositive)
{
    const auto splits = ComputeSplits(0.01f, 500.0f, 0.5f);
    for (u32 i = 0; i <= 4; ++i)
    {
        EXPECT_GT(splits[i], 0.0f) << "Split " << i << " should be positive";
    }
}

TEST_F(CascadeSplitTest, DifferentLambdasProduceDifferentDistributions)
{
    const auto uniform = ComputeSplits(0.1f, 200.0f, 0.0f);
    const auto mixed = ComputeSplits(0.1f, 200.0f, 0.5f);
    const auto logarithmic = ComputeSplits(0.1f, 200.0f, 1.0f);

    // Middle splits should differ between distributions
    for (u32 i = 1; i < 4; ++i)
    {
        EXPECT_NE(uniform[i], logarithmic[i])
            << "Uniform and logarithmic split " << i << " should differ";
    }

    // Mixed should be between uniform and logarithmic for each split
    for (u32 i = 1; i < 4; ++i)
    {
        const f32 lo = std::min(uniform[i], logarithmic[i]);
        const f32 hi = std::max(uniform[i], logarithmic[i]);
        EXPECT_GE(mixed[i], lo - 1e-5f);
        EXPECT_LE(mixed[i], hi + 1e-5f);
    }
}

// =============================================================================
// ShadowMap Light-Space Matrix Tests (no GL context needed)
// =============================================================================
// ComputeCSMCascades and the static BuildSpotLightMatrix /
// BuildPointLightFaceMatrices atlas-entry builders (issue #435) are pure math
// on a default-constructed ShadowMap (Init not required for math-only paths).

class ShadowMapMatrixTest : public ::testing::Test
{
  protected:
    ShadowMap shadowMap;
    const Levers::Tristate m_PreviousCache = Levers::CsmStaticCache();

    void TearDown() override
    {
        Levers::SetCsmStaticCache(m_PreviousCache);
    }

    void SetUp() override
    {
        // Tests select both matrix algorithms through ShadowSettings, even
        // when the process started with OLO_CSM_STATIC_CACHE forced on or off.
        Levers::SetCsmStaticCache(Levers::Tristate::Unset);
        ShadowSettings settings;
        settings.Resolution = 1024;
        settings.MaxShadowDistance = 200.0f;
        settings.CascadeSplitLambda = 0.5f;
        shadowMap.SetSettings(settings);
    }
};

TEST_F(ShadowMapMatrixTest, ComputeCSMCascadesProducesValidMatrices)
{
    const glm::vec3 lightDir(0.0f, -1.0f, 0.0f); // Straight down
    const glm::mat4 view = glm::lookAt(
        glm::vec3(0, 5, 10), glm::vec3(0, 0, 0), glm::vec3(0, 1, 0));
    const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 1000.0f);

    shadowMap.ComputeCSMCascades(lightDir, view, proj, 0.1f, 1000.0f);

    // All 4 cascade matrices should be non-identity (i.e., computed)
    for (u32 i = 0; i < ShadowMap::MAX_CSM_CASCADES; ++i)
    {
        const glm::mat4& m = shadowMap.GetCSMMatrix(i);
        EXPECT_NE(m, glm::mat4(1.0f))
            << "Cascade " << i << " matrix should not be identity";
    }
}

// A sun straight overhead: the +Y up hint is parallel to the light, and
// glm::lookAt divided by zero -- every UNCACHED cascade was NaN, which the test
// above cannot see (NaN is not identity). Both the uncached path and the
// cached one (#2091) must build finite matrices.
TEST_F(ShadowMapMatrixTest, ASunStraightOverheadBuildsFiniteCascades)
{
    const glm::mat4 view = glm::lookAt(glm::vec3(0, 5, 10), glm::vec3(0, 0, 0), glm::vec3(0, 1, 0));
    const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 1000.0f);
    for (const bool cached : { false, true })
    {
        ShadowSettings settings = shadowMap.GetSettings();
        settings.CascadeCache.Enabled = cached;
        shadowMap.SetSettings(settings);
        shadowMap.ComputeCSMCascades(glm::vec3(0.0f, -1.0f, 0.0f), view, proj, 0.1f, 1000.0f);
        for (u32 i = 0; i < ShadowMap::MAX_CSM_CASCADES; ++i)
        {
            const glm::mat4& m = shadowMap.GetCSMMatrix(i);
            for (int col = 0; col < 4; ++col)
            {
                for (int row = 0; row < 4; ++row)
                {
                    EXPECT_TRUE(std::isfinite(m[col][row]))
                        << (cached ? "cached" : "uncached") << " cascade " << i << " [" << col << "][" << row << "]";
                }
            }
        }
    }
}

TEST_F(ShadowMapMatrixTest, CascadePlaneDistancesMonotonicallyIncrease)
{
    const glm::vec3 lightDir(-0.5f, -1.0f, -0.3f);
    const glm::mat4 view = glm::lookAt(
        glm::vec3(0, 5, 10), glm::vec3(0, 0, 0), glm::vec3(0, 1, 0));
    const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 500.0f);

    shadowMap.ComputeCSMCascades(lightDir, view, proj, 0.1f, 500.0f);

    const glm::vec4& distances = shadowMap.GetCascadePlaneDistances();
    EXPECT_GT(distances.x, 0.0f);
    EXPECT_GT(distances.y, distances.x);
    EXPECT_GT(distances.z, distances.y);
    EXPECT_GT(distances.w, distances.z);
}

TEST_F(ShadowMapMatrixTest, CascadeFarPlaneCappedByMaxShadowDistance)
{
    const glm::vec3 lightDir(0.0f, -1.0f, 0.0f);
    const glm::mat4 view = glm::lookAt(
        glm::vec3(0, 5, 10), glm::vec3(0, 0, 0), glm::vec3(0, 1, 0));
    const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 1000.0f);

    shadowMap.ComputeCSMCascades(lightDir, view, proj, 0.1f, 1000.0f);

    // Last cascade far plane should not exceed MaxShadowDistance (200.0)
    const glm::vec4& distances = shadowMap.GetCascadePlaneDistances();
    EXPECT_LE(distances.w, shadowMap.GetSettings().MaxShadowDistance + 1e-3f);
}

TEST_F(ShadowMapMatrixTest, CSMMatricesProjectKnownPointToValidNDC)
{
    // Use a non-axis-aligned light direction to avoid lookAt degeneracy
    const glm::vec3 lightDir(-0.3f, -1.0f, -0.2f);
    const glm::vec3 camPos(0.0f, 5.0f, 10.0f);
    const glm::vec3 camTarget(0.0f, 5.0f, 0.0f); // Looking forward along -Z
    const glm::mat4 view = glm::lookAt(camPos, camTarget, glm::vec3(0, 1, 0));
    const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 500.0f);

    shadowMap.ComputeCSMCascades(lightDir, view, proj, 0.1f, 500.0f);

    // Test point 5 units in front of camera along its view axis
    const glm::vec4 worldPoint(0.0f, 5.0f, 5.0f, 1.0f);
    bool projectedInRange = false;

    for (u32 i = 0; i < ShadowMap::MAX_CSM_CASCADES; ++i)
    {
        const glm::vec4 clipPos = shadowMap.GetCSMMatrix(i) * worldPoint;
        if (std::abs(clipPos.w) > 1e-6f)
        {
            const glm::vec3 ndc = glm::vec3(clipPos) / clipPos.w;
            if (ndc.x >= -1.0f && ndc.x <= 1.0f &&
                ndc.y >= -1.0f && ndc.y <= 1.0f &&
                ndc.z >= -1.0f && ndc.z <= 1.0f)
            {
                projectedInRange = true;
                break;
            }
        }
    }
    EXPECT_TRUE(projectedInRange)
        << "A point in the camera frustum should project into valid NDC range in at least one cascade";
}

TEST_F(ShadowMapMatrixTest, SpotLightMatrixProducesValidPerspectiveProjection)
{
    const glm::vec3 position(5.0f, 10.0f, 5.0f);
    const glm::vec3 direction(0.0f, -1.0f, 0.0f);
    constexpr f32 outerCutoff = 30.0f; // degrees
    constexpr f32 range = 50.0f;

    const glm::mat4 m = ShadowMap::BuildSpotLightMatrix(position, direction, outerCutoff, range);
    EXPECT_NE(m, glm::mat4(1.0f)) << "Spot matrix should not be identity";
    EXPECT_NE(m, glm::mat4(0.0f)) << "Spot matrix should not be zero";

    // A point directly below the spot light should project within NDC
    const glm::vec4 targetPoint(5.0f, 0.0f, 5.0f, 1.0f);
    const glm::vec4 clipPos = m * targetPoint;
    ASSERT_GT(std::abs(clipPos.w), 1e-6f);
    const glm::vec3 ndc = glm::vec3(clipPos) / clipPos.w;

    EXPECT_GE(ndc.x, -1.0f);
    EXPECT_LE(ndc.x, 1.0f);
    EXPECT_GE(ndc.y, -1.0f);
    EXPECT_LE(ndc.y, 1.0f);
    EXPECT_GE(ndc.z, 0.0f); // Depth should be positive
    EXPECT_LE(ndc.z, 1.0f);
}

TEST_F(ShadowMapMatrixTest, AtlasEntryIndexOutOfRangeIsIgnored)
{
    const glm::mat4 m = ShadowMap::BuildSpotLightMatrix(
        glm::vec3(0.0f, 10.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 30.0f, 50.0f);
    const ShadowAtlas::TileRect rect{ 0, 0, 512 };

    // Set a valid entry first
    shadowMap.SetAtlasEntry(0, m, rect);
    const glm::mat4 before = shadowMap.GetAtlasEntryMatrix(0);

    // Out-of-range index should not crash or change existing data
    shadowMap.SetAtlasEntry(ShadowMap::MAX_SHADOW_ATLAS_ENTRIES, m * 2.0f, rect);
    shadowMap.SetAtlasEntry(ShadowMap::MAX_SHADOW_ATLAS_ENTRIES + 1, m * 2.0f, rect);

    EXPECT_EQ(shadowMap.GetAtlasEntryMatrix(0), before) << "Valid data should be unchanged";
}

TEST_F(ShadowMapMatrixTest, PointLightProduces6FaceMatrices)
{
    const glm::vec3 position(0.0f, 5.0f, 0.0f);
    constexpr f32 range = 25.0f;

    const auto faces = ShadowMap::BuildPointLightFaceMatrices(position, range);

    // All 6 face matrices should be non-identity and distinct
    for (u32 face = 0; face < 6; ++face)
    {
        EXPECT_NE(faces[face], glm::mat4(0.0f)) << "Face " << face << " matrix should not be zero";
        EXPECT_NE(faces[face], glm::mat4(1.0f)) << "Face " << face << " matrix should not be identity";
    }

    // Each face matrix should be different from every other face
    for (u32 a = 0; a < 6; ++a)
    {
        for (u32 b = a + 1; b < 6; ++b)
        {
            EXPECT_NE(faces[a], faces[b])
                << "Face " << a << " and face " << b << " matrices should differ";
        }
    }
}

TEST_F(ShadowMapMatrixTest, PointLightFaceMatricesProject90DegreeFOV)
{
    const glm::vec3 position(0.0f, 0.0f, 0.0f);
    constexpr f32 range = 25.0f;

    const auto faces = ShadowMap::BuildPointLightFaceMatrices(position, range);

    // A point on the +X axis should project to the center of face 0 (+X face)
    const glm::vec4 testPoint(10.0f, 0.0f, 0.0f, 1.0f);
    const glm::vec4 clipPos = faces[0] * testPoint;
    ASSERT_GT(std::abs(clipPos.w), 1e-6f);
    const glm::vec3 ndc = glm::vec3(clipPos) / clipPos.w;

    // Should be roughly centered in X/Y
    EXPECT_NEAR(ndc.x, 0.0f, 0.15f);
    EXPECT_NEAR(ndc.y, 0.0f, 0.15f);
    // Depth should be in [0,1]
    EXPECT_GT(ndc.z, 0.0f);
    EXPECT_LT(ndc.z, 1.0f);
}

// The shader-side atlasCubeFace() dominant-axis selector must agree with the
// face ORDER of BuildPointLightFaceMatrices: a point along each cardinal axis
// must project into the NDC centre of exactly the face the selector picks.
TEST_F(ShadowMapMatrixTest, PointFaceOrderMatchesDominantAxisSelection)
{
    const glm::vec3 position(0.0f, 0.0f, 0.0f);
    const auto faces = ShadowMap::BuildPointLightFaceMatrices(position, 25.0f);

    // CPU mirror of PBRCommon.glsl::atlasCubeFace
    const auto atlasCubeFace = [](const glm::vec3& dir) -> u32
    {
        const glm::vec3 a = glm::abs(dir);
        if (a.x >= a.y && a.x >= a.z)
            return dir.x > 0.0f ? 0u : 1u;
        if (a.y >= a.z)
            return dir.y > 0.0f ? 2u : 3u;
        return dir.z > 0.0f ? 4u : 5u;
    };

    const std::array<glm::vec3, 6> axisPoints = {
        glm::vec3(10, 0, 0), glm::vec3(-10, 0, 0),
        glm::vec3(0, 10, 0), glm::vec3(0, -10, 0),
        glm::vec3(0, 0, 10), glm::vec3(0, 0, -10)
    };

    for (const auto& p : axisPoints)
    {
        const u32 face = atlasCubeFace(p - position);
        const glm::vec4 clipPos = faces[face] * glm::vec4(p, 1.0f);
        ASSERT_GT(clipPos.w, 1e-6f) << "point must be in FRONT of its selected face";
        const glm::vec3 ndc = glm::vec3(clipPos) / clipPos.w;
        EXPECT_NEAR(ndc.x, 0.0f, 0.15f) << "axis point off-centre on its face";
        EXPECT_NEAR(ndc.y, 0.0f, 0.15f) << "axis point off-centre on its face";
        EXPECT_GT(ndc.z, 0.0f);
        EXPECT_LT(ndc.z, 1.0f);
    }
}

TEST_F(ShadowMapMatrixTest, AtlasEntryScaleOffsetMapsTileIntoAtlasUV)
{
    // A 1024 tile at pixel (2048, 1024) in a 4096 atlas maps light-space UV
    // [0,1] into atlas UV [0.5..0.75] x [0.25..0.5].
    const glm::vec4 so = ShadowAtlas::TileScaleOffset({ 2048, 1024, 1024 }, 4096);
    EXPECT_FLOAT_EQ(so.x, 0.25f);
    EXPECT_FLOAT_EQ(so.y, 0.25f);
    EXPECT_FLOAT_EQ(so.z, 0.5f);
    EXPECT_FLOAT_EQ(so.w, 0.25f);
}

// =============================================================================
// ShadowMap Per-Frame State Tests
// =============================================================================

TEST_F(ShadowMapMatrixTest, BeginFrameResetsPerFrameState)
{
    shadowMap.SetDirectionalShadowEnabled(true);
    shadowMap.SetAtlasEntryCount(7);

    shadowMap.BeginFrame();

    EXPECT_EQ(shadowMap.GetAtlasEntryCount(), 0u);
}

// =============================================================================
// AnyShadowsRequested() — the per-frame "did any light request shadows" signal
// that drives the ShadowRenderPass early-out (issue #522). Scene gates caster
// submission on this, and ShadowRenderPass::Execute gates the whole pass on it,
// so if it ever mis-reports true→false the ×N cascade/face re-submission fires
// against stale (identity) matrices; false→true silently kills real shadows.
// =============================================================================

TEST_F(ShadowMapMatrixTest, AnyShadowsRequestedFalseWhenNoLightCasts)
{
    // A freshly-begun frame with no directional/spot/point request must report
    // "no shadows this frame" — this is the state that lets the pass early-out.
    shadowMap.BeginFrame();
    EXPECT_FALSE(shadowMap.AnyShadowsRequested());
}

TEST_F(ShadowMapMatrixTest, AnyShadowsRequestedTrueForDirectional)
{
    shadowMap.BeginFrame();
    shadowMap.SetDirectionalShadowEnabled(true);
    EXPECT_TRUE(shadowMap.AnyShadowsRequested());
}

TEST_F(ShadowMapMatrixTest, AnyShadowsRequestedTrueForAtlasEntries)
{
    shadowMap.BeginFrame();
    shadowMap.SetAtlasEntryCount(1);
    EXPECT_TRUE(shadowMap.AnyShadowsRequested());
}

TEST_F(ShadowMapMatrixTest, ComputeCSMCascadesRequestsDirectionalShadow)
{
    // This mirrors the real Scene path: a directional light with CastShadows
    // drives ComputeCSMCascades, which is what flips DirectionalShadowEnabled on.
    // Without this, gating caster submission on AnyShadowsRequested() would drop
    // directional shadows entirely.
    shadowMap.BeginFrame();
    EXPECT_FALSE(shadowMap.AnyShadowsRequested());

    const glm::vec3 lightDir(0.0f, -1.0f, 0.0f);
    const glm::mat4 view = glm::lookAt(glm::vec3(0, 5, 10), glm::vec3(0, 0, 0), glm::vec3(0, 1, 0));
    const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 1000.0f);
    shadowMap.ComputeCSMCascades(lightDir, view, proj, 0.1f, 1000.0f);

    EXPECT_TRUE(shadowMap.AnyShadowsRequested())
        << "ComputeCSMCascades must mark the directional shadow as requested";
}

TEST_F(ShadowMapMatrixTest, BeginFrameClearsShadowsRequested)
{
    shadowMap.SetDirectionalShadowEnabled(true);
    shadowMap.SetAtlasEntryCount(5);
    EXPECT_TRUE(shadowMap.AnyShadowsRequested());

    // BeginFrame must clear BOTH request sources — including the directional
    // flag, which has no dedicated getter — so a frame that stops casting
    // shadows correctly early-outs the pass instead of re-using last frame's
    // stale request.
    shadowMap.BeginFrame();
    EXPECT_FALSE(shadowMap.AnyShadowsRequested());
}

TEST_F(ShadowMapMatrixTest, CascadeDebugToggle)
{
    EXPECT_FALSE(shadowMap.IsCascadeDebugEnabled());

    shadowMap.SetCascadeDebugEnabled(true);
    EXPECT_TRUE(shadowMap.IsCascadeDebugEnabled());

    shadowMap.SetCascadeDebugEnabled(false);
    EXPECT_FALSE(shadowMap.IsCascadeDebugEnabled());
}

// =============================================================================
// ShadowSettings Tests
// =============================================================================

TEST(ShadowSettingsTest, DefaultValues)
{
    ShadowSettings settings;
    EXPECT_EQ(settings.Resolution, static_cast<u32>(ShaderConstants::SHADOW_MAP_SIZE));
    EXPECT_FLOAT_EQ(settings.DepthBiasTexels, ShaderConstants::SHADOW_CSM_DEPTH_BIAS_TEXELS);
    EXPECT_FLOAT_EQ(settings.AtlasDepthBiasTexels, ShaderConstants::SHADOW_ATLAS_DEPTH_BIAS_TEXELS);
    EXPECT_FLOAT_EQ(settings.NormalBias, 0.01f);
    EXPECT_FLOAT_EQ(settings.Softness, 1.0f);
    EXPECT_FLOAT_EQ(settings.MaxShadowDistance, 200.0f);
    EXPECT_FLOAT_EQ(settings.CascadeSplitLambda, 0.5f);
    EXPECT_TRUE(settings.Enabled);
}

TEST(ShadowSettingsTest, SetSettingsUpdatesValues)
{
    ShadowMap sm;
    ShadowSettings custom;
    custom.Resolution = 2048;
    custom.DepthBiasTexels = 3.0f;
    custom.MaxShadowDistance = 500.0f;
    custom.CascadeSplitLambda = 0.7f;

    sm.SetSettings(custom);

    EXPECT_EQ(sm.GetResolution(), 2048u);
    EXPECT_FLOAT_EQ(sm.GetSettings().DepthBiasTexels, 3.0f);
    EXPECT_FLOAT_EQ(sm.GetSettings().MaxShadowDistance, 500.0f);
    EXPECT_FLOAT_EQ(sm.GetSettings().CascadeSplitLambda, 0.7f);
}

TEST(ShadowSettingsTest, EnableDisableToggle)
{
    ShadowMap sm;
    EXPECT_TRUE(sm.IsEnabled()); // Default

    sm.SetEnabled(false);
    EXPECT_FALSE(sm.IsEnabled());

    sm.SetEnabled(true);
    EXPECT_TRUE(sm.IsEnabled());
}

// =============================================================================
// CSM depth bias — the texel unit (issue #1119)
// =============================================================================
// ShadowParams.x is a constant depth bias in SHADOW-MAP TEXELS of the cascade
// doing the lookup, and calculateCascadedShadowFactorCSM turns it into that
// cascade's normalized [0,1] depth using only the light-space matrix:
//
//   biasNDC = biasTexels * length(row 2) / (resolution * length(row 0))
//
// These tests MIRROR that expression. They exist because the previous
// formulation used the authored number as normalized depth directly, and a
// cascade's orthographic depth range is 400 m of z-padding plus its own
// extent — so the engine default meant 2 m of world depth in cascade 0 and
// 13 m in cascade 3, and every sample scene rendered its ground shadows clear
// of their casters.

namespace
{
    // The shader's conversion, in C++. Rows of a column-major mat4: row r is
    // (m[0][r], m[1][r], m[2][r]).
    [[nodiscard]] f32 RowLength(const glm::mat4& m, int row)
    {
        return glm::length(glm::vec3(m[0][row], m[1][row], m[2][row]));
    }

    [[nodiscard]] f32 CascadeBiasNDC(const glm::mat4& lightSpace, u32 resolution, f32 biasTexels)
    {
        const f32 lenRow0 = std::max(RowLength(lightSpace, 0), 1.0e-8f);
        const f32 lenRow2 = RowLength(lightSpace, 2);
        return biasTexels * lenRow2 / (static_cast<f32>(resolution) * lenRow0);
    }

    // One shadow-map texel of this cascade, in world metres: the ortho maps
    // [-radius, radius] to [-1, 1], so length(row 0) == 1 / radius.
    [[nodiscard]] f32 TexelWorldSize(const glm::mat4& lightSpace, u32 resolution)
    {
        return 2.0f / (static_cast<f32>(resolution) * RowLength(lightSpace, 0));
    }

    // The cascade's orthographic depth range in metres: length(row 2) == 2 / (far - near).
    [[nodiscard]] f32 CascadeDepthRange(const glm::mat4& lightSpace)
    {
        return 2.0f / RowLength(lightSpace, 2);
    }

    // An INDEPENDENT derivation of the cascade's half-extent, replicating
    // ComputeCSMCascades from the camera alone. Without it the assertions below
    // are algebra: biasNDC carries length(row 2) and CascadeDepthRange divides
    // it straight back out, so "the bias is N texels" would hold for any matrix
    // at all, including one ComputeCSMCascades got wrong. Comparing the
    // matrix-derived texel size against this is what makes them a test of the
    // cascade rather than of the identity.
    [[nodiscard]] f32 ExpectedCascadeRadius(u32 cascade, const glm::mat4& view, const glm::mat4& projection,
                                            f32 cameraNear, f32 cameraFar, f32 maxShadowDistance, f32 lambda,
                                            u32 resolution)
    {
        constexpr u32 kCascades = ShadowMap::MAX_CSM_CASCADES;
        const f32 effectiveFar = std::min(cameraFar, maxShadowDistance);

        std::array<f32, kCascades + 1> splits{};
        splits[0] = cameraNear;
        for (u32 i = 1; i <= kCascades; ++i)
        {
            const f32 p = static_cast<f32>(i) / static_cast<f32>(kCascades);
            const f32 logSplit = cameraNear * std::pow(effectiveFar / cameraNear, p);
            const f32 uniformSplit = cameraNear + (effectiveFar - cameraNear) * p;
            splits[i] = std::lerp(uniformSplit, logSplit, lambda);
        }

        const glm::mat4 invVP = glm::inverse(projection * view);
        std::array<glm::vec3, 8> corners{};
        u32 idx = 0;
        for (i32 z = 0; z <= 1; ++z)
        {
            for (i32 y = 0; y <= 1; ++y)
            {
                for (i32 x = 0; x <= 1; ++x)
                {
                    const glm::vec4 ndc(2.0f * static_cast<f32>(x) - 1.0f, 2.0f * static_cast<f32>(y) - 1.0f,
                                        2.0f * static_cast<f32>(z) - 1.0f, 1.0f);
                    const glm::vec4 world = invVP * ndc;
                    corners[idx++] = glm::vec3(world) / world.w;
                }
            }
        }

        const glm::vec3 cameraWorldPos = glm::vec3(glm::inverse(view)[3]);
        const f32 fullRange = cameraFar - cameraNear;
        const f32 nearT = (splits[cascade] - cameraNear) / fullRange;
        const f32 farT = (splits[cascade + 1] - cameraNear) / fullRange;

        f32 radius = 0.0f;
        for (u32 i = 0; i < 4; ++i)
        {
            const glm::vec3 ray = corners[i + 4] - corners[i];
            radius = std::max(radius, glm::length(corners[i] + ray * nearT - cameraWorldPos));
            radius = std::max(radius, glm::length(corners[i] + ray * farT - cameraWorldPos));
        }
        const f32 texelsPerUnit = static_cast<f32>(resolution) / (radius * 2.0f);
        return std::ceil(radius * texelsPerUnit) / texelsPerUnit;
    }
} // namespace

TEST_F(ShadowMapMatrixTest, CSMDepthBiasIsExactlyTheAuthoredNumberOfTexels)
{
    // The whole point of the texel unit: converting the bias back to world
    // metres must give N texels of THIS cascade, in every cascade.
    constexpr f32 kBiasTexels = 2.0f;
    constexpr u32 kResolution = 1024; // the fixture's ShadowSettings::Resolution

    const glm::vec3 lightDir = glm::normalize(glm::vec3(0.55f, -0.62f, 0.56f));
    const glm::mat4 view = glm::lookAt(glm::vec3(-16, 11, 16), glm::vec3(2, 1, 1), glm::vec3(0, 1, 0));
    const glm::mat4 proj = glm::perspective(glm::radians(45.0f), 16.0f / 9.0f, 0.1f, 1000.0f);

    // With the static cache (#2091) off the cascades are the ones the
    // replication below builds; with it on, the cached cascades carry the
    // padded radius CascadeShadowCache::BuildStableCascade gives them, and the
    // reference is the texel ShadowMap reports for each cascade it built.
    for (const bool cached : { false, true })
    {
        ShadowSettings settings = shadowMap.GetSettings();
        settings.CascadeCache.Enabled = cached;
        shadowMap.SetSettings(settings);
        shadowMap.ComputeCSMCascades(lightDir, view, proj, 0.1f, 1000.0f);

        for (u32 i = 0; i < ShadowMap::MAX_CSM_CASCADES; ++i)
        {
            SCOPED_TRACE(cached ? "cache on" : "cache off");
            const glm::mat4& m = shadowMap.GetCSMMatrix(i);

            // The texel size the shader will derive must be the cascade the CPU
            // actually built — checked against a replication of ComputeCSMCascades
            // that never looks at the matrix.
            const f32 expectedTexel =
                cached ? shadowMap.GetCascadeTexelWorldSize(i)
                       : 2.0f * ExpectedCascadeRadius(i, view, proj, 0.1f, 1000.0f, 200.0f, 0.5f, kResolution) /
                             static_cast<f32>(kResolution);
            const f32 texel = TexelWorldSize(m, kResolution);
            EXPECT_NEAR(texel, expectedTexel, expectedTexel * 1.0e-3f)
                << "cascade " << i << ": the matrix's texel size does not match the cascade the splits describe";

            const f32 biasNDC = CascadeBiasNDC(m, kResolution, kBiasTexels);
            const f32 biasWorld = biasNDC * CascadeDepthRange(m);
            EXPECT_NEAR(biasWorld, kBiasTexels * expectedTexel, kBiasTexels * expectedTexel * 1.0e-3f)
                << "cascade " << i << ": the bias is not " << kBiasTexels << " texels of world depth";
        }
    }
}

TEST_F(ShadowMapMatrixTest, CSMDepthBiasStaysCentimetreScaleAcrossEveryCascade)
{
    // The #1119 regression guard, stated in the units the bug was reported in:
    // a box standing on the ground casts a shadow that touches its base, which
    // it cannot do while the depth bias is metres of world offset. The old
    // formulation produced 2.0 m in cascade 0 and 13.3 m in cascade 3 for a
    // 200 m MaxShadowDistance; the ceilings below are far below that and far
    // above anything the texel unit can produce at a sane resolution.
    constexpr f32 kBiasTexels = ShaderConstants::SHADOW_CSM_DEPTH_BIAS_TEXELS;
    constexpr u32 kResolution = 1024;

    const glm::vec3 lightDir = glm::normalize(glm::vec3(0.55f, -0.62f, 0.56f));
    const glm::mat4 view = glm::lookAt(glm::vec3(-16, 11, 16), glm::vec3(2, 1, 1), glm::vec3(0, 1, 0));
    const glm::mat4 proj = glm::perspective(glm::radians(45.0f), 16.0f / 9.0f, 0.1f, 1000.0f);
    shadowMap.ComputeCSMCascades(lightDir, view, proj, 0.1f, 1000.0f);

    // Cascade 0 covers a few metres around the camera; a caster standing on the
    // ground there must not be separated from its shadow by a visible gap.
    const glm::mat4& nearCascade = shadowMap.GetCSMMatrix(0);
    const f32 nearBiasWorld =
        CascadeBiasNDC(nearCascade, kResolution, kBiasTexels) * CascadeDepthRange(nearCascade);
    EXPECT_LT(nearBiasWorld, 0.25f) << "cascade 0 depth bias is " << nearBiasWorld << " m of world depth";

    // Even the farthest cascade, whose texels are the largest, stays inside a
    // fraction of the caster scale these scenes use.
    const glm::mat4& farCascade = shadowMap.GetCSMMatrix(ShadowMap::MAX_CSM_CASCADES - 1);
    const f32 farBiasWorld =
        CascadeBiasNDC(farCascade, kResolution, kBiasTexels) * CascadeDepthRange(farCascade);
    EXPECT_LT(farBiasWorld, 2.0f) << "cascade 3 depth bias is " << farBiasWorld << " m of world depth";
}

TEST_F(ShadowMapMatrixTest, CSMDepthBiasIsIndependentOfMaxShadowDistance)
{
    // The property the authored number lacked before: the same value must mean
    // the same thing in a 50 m scene and a 2000 m one. Measured in texels it
    // does; measured in normalized depth it did not, because the cascade's
    // depth range grows with MaxShadowDistance.
    constexpr f32 kBiasTexels = 2.0f;
    constexpr u32 kResolution = 1024;

    const glm::vec3 lightDir = glm::normalize(glm::vec3(0.4f, -0.8f, 0.45f));
    const glm::mat4 view = glm::lookAt(glm::vec3(0, 4, 12), glm::vec3(0, 0, 0), glm::vec3(0, 1, 0));
    const glm::mat4 proj = glm::perspective(glm::radians(45.0f), 16.0f / 9.0f, 0.1f, 1000.0f);

    for (const f32 maxDistance : { 50.0f, 200.0f, 2000.0f })
    {
        ShadowSettings settings = shadowMap.GetSettings();
        settings.Resolution = kResolution;
        settings.MaxShadowDistance = maxDistance;
        shadowMap.SetSettings(settings);
        shadowMap.ComputeCSMCascades(lightDir, view, proj, 0.1f, 1000.0f);

        const glm::mat4& m = shadowMap.GetCSMMatrix(0);
        const f32 biasWorld = CascadeBiasNDC(m, kResolution, kBiasTexels) * CascadeDepthRange(m);
        const f32 expectedTexel =
            2.0f * ExpectedCascadeRadius(0, view, proj, 0.1f, 1000.0f, maxDistance, 0.5f, kResolution) /
            static_cast<f32>(kResolution);
        // Both halves matter: the cascade the CPU built must be the one the
        // matrix describes, AND the authored number must still buy the same
        // count of that cascade's texels however far the shadows reach.
        EXPECT_NEAR(TexelWorldSize(m, kResolution), expectedTexel, expectedTexel * 1.0e-3f)
            << "MaxShadowDistance " << maxDistance << ": the cascade's texel size is not the one the splits imply";
        EXPECT_NEAR(biasWorld / expectedTexel, kBiasTexels, 1.0e-2f)
            << "MaxShadowDistance " << maxDistance << " changed what one authored texel means";
    }
}

// =============================================================================
// The local-light atlas's depth bias, in texels (#1533; #1119's perspective twin)
// =============================================================================
//
// The atlas compared `projCoords.z - 0.005` in a perspective entry's [0,1]
// depth, which is 0.05 d^2 metres of world depth with the 0.1 m near plane:
// 1.8 m six metres from a spot. ShadowAtlasBias.h converts a TEXEL count at the
// receiver instead, from the entry matrix alone; these tests check it against a
// derivation that never reads the matrix -- the cone angle, the near plane and
// the range the builders were handed.

namespace
{
    constexpr f32 kAtlasNear = 0.1f; // ShadowMap's spot and cube-face projections
    // The constant [0,1] depth bias the atlas used before #1533, kept here only
    // to state the defect in the units it was found in.
    constexpr f32 kOldAtlasBias = 0.005f;

    // d(z01)/d(distance) of a GL perspective with this near and far, at `d`.
    [[nodiscard]] f32 AtlasDepthSlope(f32 farPlane, f32 d)
    {
        return farPlane * kAtlasNear / ((farPlane - kAtlasNear) * d * d);
    }
} // namespace

TEST(ShadowAtlasBias, TheDepthBiasIsTheAuthoredNumberOfTexelsAtEveryDistance)
{
    constexpr f32 kOuterCutoff = 34.0f;
    constexpr f32 kRange = 16.0f;
    constexpr f32 kTile = 512.0f;
    constexpr f32 kBiasTexels = 2.0f;
    const glm::vec3 position{ 0.0f, 8.0f, 0.0f };
    const glm::vec3 direction{ 0.0f, -1.0f, 0.0f };
    const glm::mat4 entry = ShadowMap::BuildSpotLightMatrix(position, direction, kOuterCutoff, kRange);

    const AtlasEntryProjectionTerms terms = AtlasEntryTerms(entry);
    EXPECT_NEAR(terms.P00, 1.0f / std::tan(glm::radians(kOuterCutoff)), 1.0e-4f);
    EXPECT_NEAR(terms.P32, -2.0f * kRange * kAtlasNear / (kRange - kAtlasNear), 1.0e-5f);

    for (const f32 distance : { 0.5f, 1.0f, 2.0f, 4.0f, 6.0f, 8.0f, 12.0f })
    {
        const glm::vec4 clip = entry * glm::vec4(position + (direction * distance), 1.0f);
        ASSERT_NEAR(clip.w, distance, 1.0e-4f) << "clip w is the distance along the light's axis";
        const f32 texel = 2.0f * distance * std::tan(glm::radians(kOuterCutoff)) / kTile;
        EXPECT_NEAR(AtlasEntryTexelWorld(entry, kTile, clip.w), texel, texel * 1.0e-4f) << distance << " m";
        const f32 biasWorld = AtlasEntryDepthBias(entry, kTile, kBiasTexels, clip.w) / AtlasDepthSlope(kRange, distance);
        EXPECT_NEAR(biasWorld, kBiasTexels * texel, kBiasTexels * texel * 1.0e-3f)
            << distance << " m from the light: the bias is not " << kBiasTexels << " texels of world depth";
    }
}

TEST(ShadowAtlasBias, TheBiasStaysCentimetresWhereTheConstantWasMetres)
{
    // A spot six metres above the floor with a 512-texel tile. The constant is
    // computed only to state the defect in the units it was found in.
    constexpr f32 kRange = 16.0f;
    const glm::mat4 entry = ShadowMap::BuildSpotLightMatrix({ 0.0f, 6.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 34.0f, kRange);
    const f32 slope = AtlasDepthSlope(kRange, 6.0f);
    const f32 constantMetres = kOldAtlasBias / slope;
    const f32 texelMetres =
        AtlasEntryDepthBias(entry, 512.0f, ShaderConstants::SHADOW_ATLAS_DEPTH_BIAS_TEXELS, 6.0f) / slope;
    EXPECT_GT(constantMetres, 1.5f) << "the old constant was " << constantMetres << " m at 6 m";
    EXPECT_LT(texelMetres, 0.05f) << "the texel bias is " << texelMetres << " m at 6 m";
    EXPECT_GT(texelMetres, 0.005f) << "and still clears the 3x3 kernel's own plane";
}

TEST(ShadowAtlasBias, TheTermsSurviveTheCameraRelativeShiftAndVulkansRowFlip)
{
    const glm::mat4 entry = ShadowMap::BuildSpotLightMatrix({ 3.0f, 5.0f, -2.0f },
                                                            glm::normalize(glm::vec3(0.3f, -0.9f, 0.2f)), 28.0f, 20.0f);
    const AtlasEntryProjectionTerms terms = AtlasEntryTerms(entry);

    // The camera-relative shift moves the w column only (MakeViewProjectionRelative).
    const glm::mat4 relative = entry * glm::translate(glm::mat4(1.0f), glm::vec3(1250.0f, -40.0f, 890.0f));
    // Vulkan's sampling matrices negate row 1 (AdjustProjectionForShaderReconstruction).
    glm::mat4 flipped = relative;
    for (int column = 0; column < 4; ++column)
    {
        flipped[column][1] = -flipped[column][1];
    }
    for (const glm::mat4& variant : { relative, flipped })
    {
        const AtlasEntryProjectionTerms moved = AtlasEntryTerms(variant);
        EXPECT_NEAR(moved.P00, terms.P00, terms.P00 * 1.0e-5f);
        EXPECT_NEAR(moved.P32, terms.P32, std::abs(terms.P32) * 1.0e-3f);
    }
}

TEST(ShadowAtlasBias, EveryCubeFaceConvertsAsANinetyDegreeEntry)
{
    constexpr f32 kRange = 12.0f;
    const auto faces = ShadowMap::BuildPointLightFaceMatrices({ -1.0f, 2.0f, 4.0f }, kRange);
    for (sizet face = 0; face < faces.size(); ++face)
    {
        const AtlasEntryProjectionTerms terms = AtlasEntryTerms(faces[face]);
        EXPECT_NEAR(terms.P00, 1.0f, 1.0e-5f) << "face " << face;
        EXPECT_NEAR(terms.P32, -2.0f * kRange * kAtlasNear / (kRange - kAtlasNear), 1.0e-5f) << "face " << face;
    }
}

// =============================================================================
// A strand sampled at itself: one millimetre toward the light, no bias (#1533)
// =============================================================================
//
// The shadow pass culls FRONT faces, so a closed body is stored by its far side,
// and the fur on that side lies flat along the skin, millimetres behind it. A
// strand sampled at itself -- against an opaque copy, which holds none of the
// coat -- must fall behind that stored skin there, and stay in front of it on the
// lit side, where the body's whole thickness separates them. So GroomStrand.glsl
// moves it kStrandReceiverOffset toward the light with NO depth bias, in the
// cascades and the atlas alike. It replaced the surfaces' bias at the cascades (a
// centimetre along the light plus two texels of depth) and a texel and a half of
// the entry at the atlas, both of which carried that fur back in front of its
// skin: every casting light lit the fur on the far side of the body.

namespace
{
    constexpr f32 kStrandReceiverOffset = 0.001f; // GroomStrand.glsl's OLO_GROOM_STRAND_RECEIVER_OFFSET

    [[nodiscard]] std::string ReadGroomStrandShader()
    {
        const std::filesystem::path path =
            std::filesystem::path{ OLO_TEST_EDITOR_ROOT } / "assets" / "shaders" / "GroomStrand.glsl";
        std::ifstream file(path, std::ios::binary);
        return { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
    }
} // namespace

TEST(GroomStrandShadowReceiver, TheShaderMovesAStrandOneMillimetreTowardTheLight)
{
    const std::string source = ReadGroomStrandShader();
    ASSERT_FALSE(source.empty()) << "GroomStrand.glsl was not found under OLO_TEST_EDITOR_ROOT";
    const std::string tag = "const float OLO_GROOM_STRAND_RECEIVER_OFFSET = ";
    const sizet at = source.find(tag);
    ASSERT_NE(at, std::string::npos) << "the strand's receiver offset is gone from GroomStrand.glsl";
    EXPECT_FLOAT_EQ(std::stof(source.substr(at + tag.size(), 8)), kStrandReceiverOffset);
}

TEST(GroomStrandShadowReceiver, FurOnTheFarSideOfTheBodyFallsBehindItsStoredSkin)
{
    // The dog's first cascade at its hero framings: a 4096 map over a sphere
    // about 3.5 m in radius, so a texel of ~1.7 mm, and fur standing 2-8 mm off
    // its skin. Depth along the light past the stored far-side skin, after the
    // receiver's offset: positive is behind it, in the body's shadow.
    constexpr f32 kTexel = 2.0f * 3.5f / 4096.0f;
    constexpr f32 kSurfacesNormalBias = 0.01f; // DirectionalLightComponent::m_ShadowNormalBias
    for (const f32 standOff : { 0.002f, 0.003f, 0.005f, 0.008f })
    {
        const f32 strand = standOff - kStrandReceiverOffset;
        const f32 surfaces = standOff - (kSurfacesNormalBias + (ShaderConstants::SHADOW_CSM_DEPTH_BIAS_TEXELS * kTexel));
        EXPECT_GT(strand, 0.0f) << "fur " << standOff * 1000.0f << " mm off the far-side skin reads lit";
        EXPECT_LT(surfaces, 0.0f) << "the surfaces' bias this replaced shadowed fur " << standOff * 1000.0f << " mm off";
    }
    // On the lit side the stored depth is the far side, a body's thickness
    // away: an ear, 3 mm thick, still stands its fur in front of it.
    constexpr f32 kEar = 0.003f;
    EXPECT_LT(-kEar - kStrandReceiverOffset, 0.0f);
}

TEST(GroomStrandShadowReceiver, AStrandStaysUnderAThinOccluderAtEveryDistance)
{
    // An occluder 5 mm above short fur, along the light, under a 20-degree spot
    // with a 512-texel tile. A millimetre stays beneath it at any distance; the
    // texel and a half of the entry it replaced stepped past it from about 2.5 m
    // out, and the centimetre before that everywhere.
    constexpr f32 kGap = 0.005f;
    const glm::mat4 entry =
        ShadowMap::BuildSpotLightMatrix({ 0.0f, 12.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 20.0f, 20.0f);
    for (const f32 distance : { 0.75f, 1.5f, 3.0f, 6.0f })
    {
        EXPECT_LT(kStrandReceiverOffset, kGap) << distance << " m";
        const f32 texelOffset = ShaderConstants::SHADOW_ATLAS_NORMAL_OFFSET_TEXELS * AtlasEntryTexelWorld(entry, 512.0f, distance);
        if (distance >= 3.0f)
        {
            EXPECT_GT(texelOffset, kGap) << distance << " m: the offset this replaced did not step past it";
        }
    }
}

// =============================================================================
// UBO Structure Layout Tests
// =============================================================================

TEST(ShadowUBOTest, StructSizeIsNonZero)
{
    EXPECT_GT(UBOStructures::ShadowUBO::GetSize(), 0u);
}

TEST(ShadowUBOTest, StructSizeMultipleOf16)
{
    // GPU UBOs typically require 16-byte alignment (std140 layout)
    EXPECT_EQ(UBOStructures::ShadowUBO::GetSize() % 16, 0u);
}

TEST(ShadowUBOTest, MaxConstants)
{
    EXPECT_EQ(UBOStructures::ShadowUBO::MAX_CSM_CASCADES, 4u);
    // The budgeted atlas (issue #435) replaced the fixed 4-spot / 4-point
    // caps: the entry budget must comfortably exceed the old 4 + 4*6 = 28
    // entries the fixed layout could express.
    EXPECT_EQ(UBOStructures::ShadowUBO::MAX_SHADOW_ATLAS_ENTRIES, 48u);
    EXPECT_GT(UBOStructures::ShadowUBO::MAX_SHADOW_ATLAS_ENTRIES, 4u + 4u * 6u);
}

TEST(ShadowUBOTest, DefaultInitializationZeroed)
{
    UBOStructures::ShadowUBO ubo{};
    EXPECT_EQ(ubo.DirectionalShadowEnabled, 0);
    EXPECT_EQ(ubo.AtlasEntryCount, 0);
    EXPECT_EQ(ubo.ShadowMapResolution, 0);
    EXPECT_EQ(ubo.AtlasResolution, 0);
    EXPECT_EQ(ubo.CascadeDebugEnabled, 0);
}

// =============================================================================
// Texture2DArray Type Tests (no GL context — interface/type checks only)
// =============================================================================

TEST(Texture2DArrayTest, IsRefCounted)
{
    static_assert(std::is_base_of_v<RefCounted, Texture2DArray>,
                  "Texture2DArray must be RefCounted");
    SUCCEED();
}

TEST(Texture2DArrayTest, IsAbstract)
{
    static_assert(std::is_abstract_v<Texture2DArray>,
                  "Texture2DArray must be abstract (platform-implemented)");
    SUCCEED();
}

TEST(Texture2DArraySpecificationTest, DefaultValues)
{
    Texture2DArraySpecification spec;
    EXPECT_EQ(spec.Width, 1024u);
    EXPECT_EQ(spec.Height, 1024u);
    EXPECT_EQ(spec.Layers, 1u);
    EXPECT_EQ(spec.Format, Texture2DArrayFormat::DEPTH_COMPONENT32F);
    EXPECT_FALSE(spec.DepthComparisonMode);
}

TEST(Texture2DArraySpecificationTest, FormatEnumValues)
{
    // Ensure all expected formats exist
    EXPECT_NE(Texture2DArrayFormat::DEPTH_COMPONENT32F, Texture2DArrayFormat::RGBA8);
    EXPECT_NE(Texture2DArrayFormat::RGBA16F, Texture2DArrayFormat::RGBA32F);
}

// =============================================================================
// ShaderBindingLayout Shadow Constants Tests
// =============================================================================

TEST(ShaderBindingLayoutTest, ShadowUBOBinding)
{
    EXPECT_EQ(ShaderBindingLayout::UBO_SHADOW, 6u);
}

TEST(ShaderBindingLayoutTest, ShadowTextureBindings)
{
    EXPECT_EQ(ShaderBindingLayout::TEX_SHADOW, 8u);
    // The atlas took the old spot-array slot; the four freed point-cubemap
    // slots (14-17) no longer have constants.
    EXPECT_EQ(ShaderBindingLayout::TEX_SHADOW_ATLAS, 13u);
    EXPECT_EQ(ShaderBindingLayout::TEX_SHADOW_CSM_RAW, 33u);
    EXPECT_EQ(ShaderBindingLayout::TEX_SHADOW_ATLAS_RAW, 34u);
}

TEST(ShaderBindingLayoutTest, ShadowBindingsDoNotConflict)
{
    // Shadow bindings should not overlap with other bindings
    EXPECT_NE(ShaderBindingLayout::UBO_SHADOW, ShaderBindingLayout::UBO_CAMERA);
    EXPECT_NE(ShaderBindingLayout::UBO_SHADOW, ShaderBindingLayout::UBO_MULTI_LIGHTS);

    EXPECT_NE(ShaderBindingLayout::TEX_SHADOW, ShaderBindingLayout::TEX_DIFFUSE);
    EXPECT_NE(ShaderBindingLayout::TEX_SHADOW, ShaderBindingLayout::TEX_NORMAL);
    EXPECT_NE(ShaderBindingLayout::TEX_SHADOW_ATLAS, ShaderBindingLayout::TEX_SHADOW);
    EXPECT_NE(ShaderBindingLayout::TEX_SHADOW_ATLAS_RAW, ShaderBindingLayout::TEX_SHADOW_CSM_RAW);
}
