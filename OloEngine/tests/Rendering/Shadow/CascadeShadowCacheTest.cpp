// OLO_TEST_LAYER: L1
// =============================================================================
// CascadeShadowCacheTest.cpp
//
// The math and bookkeeping contracts of the cached directional cascades
// (#2091, CascadeShadowCache.h). A cached cascade is redrawn only when its
// matrix changes bitwise, so the property everything rests on is that the
// matrix does NOT change while nothing moves -- the camera turning on the
// spot, or creeping inside its light-space cell -- and DOES change on every
// event that must redraw it. The rest pins the static-caster bookkeeping and
// the per-frame decision. The rendered half is CachedShadowCascadeEvidenceTest.
// =============================================================================

#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/ShaderLibrary.h"
#include "OloEngine/Renderer/Shadow/CascadeShadowCache.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Renderer/Shadow/ShadowProgramRevisions.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

using namespace OloEngine;                     // NOLINT(google-build-using-namespace)
namespace CSC = OloEngine::CascadeShadowCache; // NOLINT(misc-unused-alias-decls)

namespace
{
    const glm::vec3 kSun = glm::normalize(glm::vec3(0.35f, -0.8f, 0.45f));

    // Every point of the sphere around `centre` lands inside the cascade's
    // clip volume: the six extreme points along the light-space axes.
    [[nodiscard]] bool SphereInside(const glm::mat4& viewProjection, const glm::vec3& centre, const f32 radius,
                                    const glm::vec3& lightDirection)
    {
        const glm::vec3 up = std::abs(lightDirection.y) > 0.999f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
        const glm::vec3 right = glm::normalize(glm::cross(lightDirection, up));
        const glm::vec3 trueUp = glm::cross(right, lightDirection);
        const std::array<glm::vec3, 6> axes{ right, -right, trueUp, -trueUp, lightDirection, -lightDirection };
        for (const glm::vec3& axis : axes)
        {
            const glm::vec4 clip = viewProjection * glm::vec4(centre + axis * radius, 1.0f);
            const glm::vec3 ndc = glm::vec3(clip) / clip.w;
            if (std::abs(ndc.x) > 1.0f || std::abs(ndc.y) > 1.0f || ndc.z < -1.0f || ndc.z > 1.0f)
                return false;
        }
        return true;
    }

    struct CameraPose
    {
        glm::vec3 Position;
        glm::vec3 Target;
    };

    constexpr f32 kFov = 55.0f;
    constexpr f32 kAspect = 16.0f / 9.0f;
    constexpr f32 kNear = 0.5f;
    constexpr f32 kFar = 3000.0f;

    void ComputeFor(ShadowMap& shadowMap, const CameraPose& pose, const glm::vec3& sun = kSun)
    {
        const glm::mat4 view = glm::lookAt(pose.Position, pose.Target, glm::vec3(0, 1, 0));
        const glm::mat4 projection = glm::perspective(glm::radians(kFov), kAspect, kNear, kFar);
        shadowMap.ComputeCSMCascades(sun, view, projection, kNear, kFar);
    }

    [[nodiscard]] std::array<glm::mat4, ShadowMap::MAX_CSM_CASCADES> Matrices(const ShadowMap& shadowMap)
    {
        std::array<glm::mat4, ShadowMap::MAX_CSM_CASCADES> out{};
        for (u32 c = 0; c < ShadowMap::MAX_CSM_CASCADES; ++c)
            out[c] = shadowMap.GetCSMMatrix(c);
        return out;
    }

    [[nodiscard]] glm::vec3 RotatedAboutY(const glm::vec3& direction, const f32 degrees)
    {
        return glm::vec3(glm::rotate(glm::mat4(1.0f), glm::radians(degrees), glm::vec3(0, 1, 0)) * glm::vec4(direction, 0.0f));
    }

    class CachedCascadeMatrixTest : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            Levers::SetCsmStaticCache(Levers::Tristate::Unset);
            ShadowSettings settings;
            settings.Resolution = 2048;
            settings.MaxShadowDistance = 1800.0f;
            settings.CascadeSplitLambda = 0.8f;
            settings.CascadeCache.Enabled = true;
            settings.CascadeCache.FirstCachedCascade = 1;
            m_ShadowMap.SetSettings(settings);
        }
        // The value the process started this test with (a run under
        // OLO_CSM_STATIC_CACHE=0 keeps testing the forced-off path after it).
        void TearDown() override
        {
            Levers::SetCsmStaticCache(m_LeverWas);
        }

        const Levers::Tristate m_LeverWas = Levers::CsmStaticCache();
        ShadowMap m_ShadowMap;
    };
} // namespace

// ---- The stable matrix --------------------------------------------------------

TEST(CascadeShadowCacheTest, StableCascadeCoversTheCameraSphereWhereverTheCameraSitsInItsCell)
{
    constexpr f32 kRadius = 400.0f;
    constexpr u32 kResolution = 2048;
    const glm::vec3 home(10.0f, 300.0f, -20.0f);
    CSC::CellState cell;
    const CSC::StableCascade first = CSC::BuildStableCascade(kSun, home, cell, kRadius, kResolution, 16, 200.0f);
    const f32 cellSize = 16.0f * first.TexelWorldSize;
    // Walk the camera across its cell's whole hysteresis range, measured from
    // the centre of the cell the first build chose: the matrix stays, and the
    // camera's sphere must still fit.
    const glm::mat4 rotation = glm::lookAt(glm::vec3(0.0f), kSun, glm::vec3(0, 1, 0));
    const glm::mat3 toWorld = glm::transpose(glm::mat3(rotation));
    const glm::vec3 cellCentre = glm::vec3(cell.Index) * cellSize;
    for (const f32 step : { -0.74f, -0.5f, -0.25f, 0.0f, 0.25f, 0.5f, 0.74f })
    {
        const glm::vec3 camera = toWorld * (cellCentre + glm::vec3(step, -step, step) * cellSize);
        CSC::CellState probe = cell;
        const CSC::StableCascade stable = CSC::BuildStableCascade(kSun, camera, probe, kRadius, kResolution, 16, 200.0f);
        EXPECT_TRUE(Math::BitwiseEqual(stable.ViewProjection, first.ViewProjection)) << "step " << step;
        EXPECT_TRUE(SphereInside(stable.ViewProjection, camera, kRadius, kSun)) << "step " << step;
    }
    // The half-extent is the cover radius plus the hysteresis reach, and a
    // texel is the extent over the resolution.
    EXPECT_NEAR(first.HalfExtent, kRadius + CSC::kCellReach * cellSize, 1e-2f);
    EXPECT_NEAR(first.TexelWorldSize * static_cast<f32>(kResolution), 2.0f * first.HalfExtent, 1e-2f);
}

TEST(CascadeShadowCacheTest, StableCascadeChangesOnceTheCameraLeavesItsCell)
{
    CSC::CellState cell;
    const glm::vec3 home(123.4f, 250.0f, -67.8f);
    const CSC::StableCascade a = CSC::BuildStableCascade(kSun, home, cell, 300.0f, 1024, 16, 200.0f);
    const f32 cellSize = 16.0f * a.TexelWorldSize;
    const glm::mat4 rotation = glm::lookAt(glm::vec3(0.0f), kSun, glm::vec3(0, 1, 0));
    const glm::mat3 toWorld = glm::transpose(glm::mat3(rotation));

    const CSC::StableCascade b = CSC::BuildStableCascade(kSun, home + toWorld * glm::vec3(1.5f * cellSize, 0, 0), cell, 300.0f,
                                                         1024, 16, 200.0f);
    EXPECT_FALSE(Math::BitwiseEqual(a.ViewProjection, b.ViewProjection));
    EXPECT_TRUE(SphereInside(b.ViewProjection, home + toWorld * glm::vec3(1.5f * cellSize, 0, 0), 300.0f, kSun));
}

TEST(CascadeShadowCacheTest, ACameraRestingOnACellBoundaryKeepsOneCell)
{
    CSC::CellState probeCell;
    const CSC::StableCascade probe = CSC::BuildStableCascade(kSun, glm::vec3(0.0f), probeCell, 300.0f, 1024, 16, 200.0f);
    const f32 cellSize = 16.0f * probe.TexelWorldSize;
    // A camera jittering across the boundary between two cells.
    const glm::mat4 rotation = glm::lookAt(glm::vec3(0.0f), kSun, glm::vec3(0, 1, 0));
    const glm::mat3 toWorld = glm::transpose(glm::mat3(rotation));
    const glm::vec3 boundary = toWorld * glm::vec3(0.5f * cellSize, 0.0f, 0.0f);
    const glm::vec3 jitter = toWorld * glm::vec3(0.02f * cellSize, 0.0f, 0.0f);

    CSC::CellState resting;
    const glm::mat4 reference = CSC::BuildStableCascade(kSun, boundary - jitter, resting, 300.0f, 1024, 16, 200.0f).ViewProjection;
    for (int frame = 0; frame < 20; ++frame)
    {
        const glm::vec3 camera = (frame % 2 == 0) ? boundary + jitter : boundary - jitter;
        const glm::mat4 now = CSC::BuildStableCascade(kSun, camera, resting, 300.0f, 1024, 16, 200.0f).ViewProjection;
        EXPECT_TRUE(Math::BitwiseEqual(reference, now)) << "frame " << frame;
    }
}

TEST(CascadeShadowCacheTest, ASunStraightOverheadStillBuildsACoveringMatrix)
{
    CSC::CellState cell;
    const CSC::StableCascade stable = CSC::BuildStableCascade(glm::vec3(0, -1, 0), glm::vec3(5, 50, 5), cell, 100.0f, 1024, 16, 200.0f);
    for (int col = 0; col < 4; ++col)
    {
        for (int row = 0; row < 4; ++row)
            EXPECT_TRUE(std::isfinite(stable.ViewProjection[col][row]));
    }
    EXPECT_TRUE(SphereInside(stable.ViewProjection, glm::vec3(5, 50, 5), 100.0f, glm::vec3(0, -1, 0)));
}

TEST(CascadeShadowCacheTest, CoverRadiusGrowsAtOnceAndShrinksOnlyPastTenPercent)
{
    const f32 first = CSC::CoverRadiusWithHysteresis(0.0f, 100.0f);
    EXPECT_FLOAT_EQ(first, 100.0f * CSC::kRadiusGrowHeadroom);
    EXPECT_FLOAT_EQ(CSC::CoverRadiusWithHysteresis(first, 100.0f), first); // float noise
    EXPECT_FLOAT_EQ(CSC::CoverRadiusWithHysteresis(first, 95.0f), first);  // a small shrink keeps it
    EXPECT_FLOAT_EQ(CSC::CoverRadiusWithHysteresis(first, 102.0f), 102.0f * CSC::kRadiusGrowHeadroom);
    EXPECT_FLOAT_EQ(CSC::CoverRadiusWithHysteresis(first, 80.0f), 80.0f * CSC::kRadiusGrowHeadroom);
    EXPECT_FLOAT_EQ(CSC::CoverRadiusWithHysteresis(first, std::nanf("")), first);
}

TEST(CascadeShadowCacheTest, SunLatchHoldsInsideTheThresholdAndFollowsPastIt)
{
    CSC::SunDirectionLatch latch;
    EXPECT_TRUE(Math::BitwiseEqual(latch.Update(kSun, 0.1f), kSun));
    EXPECT_TRUE(Math::BitwiseEqual(latch.Update(RotatedAboutY(kSun, 0.05f), 0.1f), kSun));
    const glm::vec3 moved = RotatedAboutY(kSun, 0.2f);
    EXPECT_TRUE(Math::BitwiseEqual(latch.Update(moved, 0.1f), moved));
}

// ---- The matrices ShadowMap builds ------------------------------------------

TEST_F(CachedCascadeMatrixTest, CachedCascadesKeepTheirMatricesWhileTheCameraTurnsOnTheSpot)
{
    const glm::vec3 eye(40.0f, 320.0f, 260.0f);
    ComputeFor(m_ShadowMap, { eye, glm::vec3(0.0f) });
    EXPECT_EQ(m_ShadowMap.GetCachedCascadeMask(), 0b1110u);
    const auto before = Matrices(m_ShadowMap);

    // Turn the camera to the side and pitch it: the cached cascades must not
    // move; the uncached near cascade does (its depth range follows the
    // rotated frustum), which is what makes this test bite.
    ComputeFor(m_ShadowMap, { eye, glm::vec3(180.0f, 40.0f, 90.0f) });
    const auto after = Matrices(m_ShadowMap);
    EXPECT_FALSE(Math::BitwiseEqual(before[0], after[0]));
    for (u32 c = 1; c < ShadowMap::MAX_CSM_CASCADES; ++c)
        EXPECT_TRUE(Math::BitwiseEqual(before[c], after[c])) << "cascade " << c;
}

TEST_F(CachedCascadeMatrixTest, CachedCascadesFollowASunStepButNotASunNudge)
{
    const CameraPose pose{ glm::vec3(0.0f, 300.0f, 300.0f), glm::vec3(0.0f) };
    ComputeFor(m_ShadowMap, pose);
    const auto before = Matrices(m_ShadowMap);

    ComputeFor(m_ShadowMap, pose, RotatedAboutY(kSun, 0.05f));
    const auto afterNudge = Matrices(m_ShadowMap);
    for (u32 c = 1; c < ShadowMap::MAX_CSM_CASCADES; ++c)
        EXPECT_TRUE(Math::BitwiseEqual(before[c], afterNudge[c])) << "cascade " << c;

    ComputeFor(m_ShadowMap, pose, RotatedAboutY(kSun, 1.0f));
    const auto afterStep = Matrices(m_ShadowMap);
    for (u32 c = 1; c < ShadowMap::MAX_CSM_CASCADES; ++c)
        EXPECT_FALSE(Math::BitwiseEqual(before[c], afterStep[c])) << "cascade " << c;
}

TEST_F(CachedCascadeMatrixTest, CachedCascadesCoverTheirSliceOfTheFrustum)
{
    // The cached matrix is built from a quantised centre and a padded radius;
    // every corner of the camera's frustum slice must still land inside it.
    const CameraPose pose{ glm::vec3(30.0f, 280.0f, 310.0f), glm::vec3(-50.0f, 0.0f, 0.0f) };
    ComputeFor(m_ShadowMap, pose);
    const glm::mat4 invView = glm::inverse(glm::lookAt(pose.Position, pose.Target, glm::vec3(0, 1, 0)));
    const glm::vec4 splits = m_ShadowMap.GetCascadePlaneDistances();
    const std::array<f32, 4> nearSplit{ kNear, splits.x, splits.y, splits.z };
    const std::array<f32, 4> farSplit{ splits.x, splits.y, splits.z, splits.w };
    const f32 tanY = std::tan(glm::radians(kFov) * 0.5f);
    const f32 tanX = tanY * kAspect;
    for (u32 c = 1; c < ShadowMap::MAX_CSM_CASCADES; ++c)
    {
        for (const f32 depth : { nearSplit[c], farSplit[c] })
        {
            for (const glm::vec2 corner : { glm::vec2(-1, -1), glm::vec2(1, -1), glm::vec2(-1, 1), glm::vec2(1, 1) })
            {
                const glm::vec4 world = invView * glm::vec4(corner.x * tanX * depth, corner.y * tanY * depth, -depth, 1.0f);
                const glm::vec4 clip = m_ShadowMap.GetCSMMatrix(c) * world;
                const glm::vec3 ndc = glm::vec3(clip) / clip.w;
                EXPECT_LE(std::abs(ndc.x), 1.0f) << "cascade " << c;
                EXPECT_LE(std::abs(ndc.y), 1.0f) << "cascade " << c;
                EXPECT_GE(ndc.z, -1.0f) << "cascade " << c;
                EXPECT_LE(ndc.z, 1.0f) << "cascade " << c;
            }
        }
    }
}

TEST_F(CachedCascadeMatrixTest, TheLeverOffRestoresTheUncachedMatrices)
{
    const CameraPose pose{ glm::vec3(0.0f, 300.0f, 300.0f), glm::vec3(0.0f) };
    Levers::SetCsmStaticCache(Levers::Tristate::Off);
    ComputeFor(m_ShadowMap, pose);
    EXPECT_EQ(m_ShadowMap.GetCachedCascadeMask(), 0u);
    const auto uncached = Matrices(m_ShadowMap);

    Levers::SetCsmStaticCache(Levers::Tristate::Unset);
    ShadowMap reference;
    ShadowSettings settings = m_ShadowMap.GetSettings();
    settings.CascadeCache.Enabled = false;
    reference.SetSettings(settings);
    ComputeFor(reference, pose);
    for (u32 c = 0; c < ShadowMap::MAX_CSM_CASCADES; ++c)
        EXPECT_TRUE(Math::BitwiseEqual(uncached[c], reference.GetCSMMatrix(c))) << "cascade " << c;
}

TEST_F(CachedCascadeMatrixTest, BeginFrameClearsTheCachedMask)
{
    ComputeFor(m_ShadowMap, { glm::vec3(0.0f, 300.0f, 300.0f), glm::vec3(0.0f) });
    EXPECT_NE(m_ShadowMap.GetCachedCascadeMask(), 0u);
    m_ShadowMap.BeginFrame();
    EXPECT_EQ(m_ShadowMap.GetCachedCascadeMask(), 0u);
}

// ---- Static casters and the per-frame decision -------------------------------

TEST(CascadeShadowCacheTest, ACasterBecomesStaticAfterNFramesAndReportsEnteringOnce)
{
    CSC::StaticCasterTracker tracker;
    const BoundingBox box(glm::vec3(0.0f), glm::vec3(1.0f));
    std::vector<BoundingBox> left;
    u32 entries = 0;
    for (u32 frame = 1; frame <= 6; ++frame)
    {
        (void)tracker.BeginFrame(4u);
        bool entered = false;
        const bool isStatic = tracker.Observe(42u, box, 4u, entered);
        EXPECT_EQ(isStatic, frame >= 4u) << "frame " << frame;
        entries += entered ? 1u : 0u;
        tracker.EndFrame(4u, [&](const BoundingBox& b)
                         { left.push_back(b); });
    }
    EXPECT_EQ(entries, 1u);
    EXPECT_TRUE(left.empty());

    // It stops being submitted: it leaves the static set, with its bounds.
    (void)tracker.BeginFrame(4u);
    tracker.EndFrame(4u, [&](const BoundingBox& b)
                     { left.push_back(b); });
    ASSERT_EQ(left.size(), 1u);
    EXPECT_TRUE(Math::BitwiseEqual(left[0].Max, box.Max));
    EXPECT_TRUE(tracker.IsEmpty());
}

TEST(CascadeShadowCacheTest, AMovingCasterNeverBecomesStaticAndLeavesNoStaticChange)
{
    CSC::StaticCasterTracker tracker;
    std::vector<BoundingBox> left;
    for (u32 frame = 0; frame < 10; ++frame)
    {
        const glm::mat4 transform = glm::translate(glm::mat4(1.0f), glm::vec3(static_cast<f32>(frame), 0, 0));
        (void)tracker.BeginFrame(4u);
        bool entered = false;
        const u64 identity = CSC::MeshCasterIdentity(7u, 36u, 0u, false, transform);
        EXPECT_FALSE(tracker.Observe(identity, BoundingBox(glm::vec3(0.0f), glm::vec3(1.0f)), 4u, entered));
        EXPECT_FALSE(entered);
        tracker.EndFrame(4u, [&](const BoundingBox& b)
                         { left.push_back(b); });
    }
    // Each frame's identity was dynamic when it left: no static-set change.
    EXPECT_TRUE(left.empty());
}

TEST(CascadeShadowCacheTest, AChangedStaticThresholdForgetsTheStaticSetAndAsksForARedraw)
{
    const BoundingBox box(glm::vec3(0.0f), glm::vec3(1.0f));
    const auto run = [&](CSC::StaticCasterTracker& tracker, const u32 threshold, const u32 frames)
    {
        bool isStatic = false;
        for (u32 frame = 0; frame < frames; ++frame)
        {
            EXPECT_FALSE(tracker.BeginFrame(threshold));
            bool entered = false;
            isStatic = tracker.Observe(42u, box, threshold, entered);
            tracker.EndFrame(threshold, [](const BoundingBox&) {});
        }
        return isStatic;
    };
    for (const u32 changed : { 2u, 8u })
    {
        SCOPED_TRACE(changed);
        CSC::StaticCasterTracker tracker;
        // Age 3 of 4: not static yet, and the same threshold asks for nothing.
        EXPECT_FALSE(run(tracker, 4u, 3u));
        // Lowered under its age the caster would turn static without entering,
        // raised it would leave without a departure: either way the tracker
        // starts over and the caller redraws every static layer.
        EXPECT_TRUE(tracker.BeginFrame(changed));
        EXPECT_TRUE(tracker.IsEmpty());
        bool entered = false;
        EXPECT_FALSE(tracker.Observe(42u, box, changed, entered));
        tracker.EndFrame(changed, [](const BoundingBox&) {});
        // ...and it ages in under the new threshold, entering once.
        EXPECT_TRUE(run(tracker, changed, changed - 1u));
    }
    // An empty tracker has no static layer to redraw.
    CSC::StaticCasterTracker empty;
    EXPECT_FALSE(empty.BeginFrame(4u));
    EXPECT_FALSE(empty.BeginFrame(9u));
}

// A cascade that changes size gives a resting caster another level (#2196): another geometry in the same
// place. It must be static in that frame, not after the threshold again.
TEST(CascadeShadowCacheTest, ACasterThatChangesItsLevelInPlaceStaysStatic)
{
    constexpr u32 kAfter = 4u;
    const BoundingBox box(glm::vec3(0.0f), glm::vec3(1.0f));
    const BoundingBox elsewhere(glm::vec3(2.0f), glm::vec3(3.0f));
    struct Frame
    {
        bool Static = false;
        bool Entered = false;
        u32 Left = 0;
    };
    const auto run = [](CSC::StaticCasterTracker& tracker, const u64 identity, const BoundingBox& bounds, const bool levelsMayChange)
    {
        Frame frame;
        EXPECT_FALSE(tracker.BeginFrame(kAfter, levelsMayChange));
        frame.Static = tracker.Observe(identity, bounds, kAfter, frame.Entered);
        tracker.EndFrame(kAfter, [&](const BoundingBox&)
                         { ++frame.Left; });
        return frame;
    };
    const auto rest = [&](CSC::StaticCasterTracker& tracker, const BoundingBox& bounds, const u32 frames)
    {
        for (u32 i = 0; i < frames; ++i)
            (void)run(tracker, 1u, bounds, false);
    };

    // Both changes of the static set fall into the frame of the change, and none after it.
    CSC::StaticCasterTracker tracker;
    rest(tracker, box, kAfter);
    const Frame change = run(tracker, 2u, box, true);
    EXPECT_TRUE(change.Static);
    EXPECT_TRUE(change.Entered);
    EXPECT_EQ(change.Left, 1u);
    const Frame after = run(tracker, 2u, box, false);
    EXPECT_TRUE(after.Static);
    EXPECT_FALSE(after.Entered);
    EXPECT_EQ(after.Left, 0u);

    // Without a cascade that changed, a new geometry in a place ages in like any other.
    EXPECT_FALSE(run(tracker, 3u, box, false).Static);

    // Nor does one take over that moved, whose predecessor still moved, or whose place is unknown.
    CSC::StaticCasterTracker moved;
    rest(moved, box, kAfter);
    EXPECT_FALSE(run(moved, 2u, elsewhere, true).Static);
    CSC::StaticCasterTracker young;
    rest(young, box, kAfter - 1u);
    EXPECT_FALSE(run(young, 2u, box, true).Static);
    CSC::StaticCasterTracker unbounded;
    rest(unbounded, NoBounds, kAfter);
    EXPECT_FALSE(run(unbounded, 2u, NoBounds, true).Static);
}

TEST(CascadeShadowCacheTest, MeshCasterIdentitySeesEveryDrawInput)
{
    const glm::mat4 transform = glm::translate(glm::mat4(1.0f), glm::vec3(1, 2, 3));
    const u64 base = CSC::MeshCasterIdentity(5u, 36u, 0u, false, transform);
    EXPECT_EQ(base, CSC::MeshCasterIdentity(5u, 36u, 0u, false, transform));
    EXPECT_NE(base, CSC::MeshCasterIdentity(6u, 36u, 0u, false, transform));
    EXPECT_NE(base, CSC::MeshCasterIdentity(5u, 42u, 0u, false, transform));
    EXPECT_NE(base, CSC::MeshCasterIdentity(5u, 36u, 12u, false, transform));
    EXPECT_NE(base, CSC::MeshCasterIdentity(5u, 36u, 0u, true, transform));
    // The cascade mask (#2086): a caster limited to cascades 0-1 is not the
    // one that drew into every cascade.
    EXPECT_NE(base, CSC::MeshCasterIdentity(5u, 36u, 0u, false, transform, 0x3u));
    EXPECT_EQ(base, CSC::MeshCasterIdentity(5u, 36u, 0u, false, transform, 0xFFu));
    glm::mat4 nudged = transform;
    nudged[3][0] = std::nextafter(nudged[3][0], 2.0f);
    EXPECT_NE(base, CSC::MeshCasterIdentity(5u, 36u, 0u, false, nudged));
}

TEST(CascadeShadowCacheTest, DecideRebuildsInvalidLayersAndCopiesOnlyOverWhatMoved)
{
    EXPECT_EQ(CSC::Decide({ .Invalid = true, .LiveDirty = false, .HoldThisFrame = true }), CSC::Action::Rebuild);
    EXPECT_EQ(CSC::Decide({ .Invalid = false, .LiveDirty = true, .HoldThisFrame = true }), CSC::Action::Hold);
    EXPECT_EQ(CSC::Decide({ .Invalid = false, .LiveDirty = true, .HoldThisFrame = false }), CSC::Action::Restore);
    EXPECT_EQ(CSC::Decide({ .Invalid = false, .LiveDirty = false, .HoldThisFrame = false }), CSC::Action::Reuse);
}

TEST(CascadeShadowCacheTest, RefreshVisitsEveryCachedCascadeOncePerRotation)
{
    std::vector<i32> picked;
    for (u64 frame = 0; frame < 12; ++frame)
    {
        if (const i32 cascade = CSC::RefreshCascade(0b1110u, frame, 4u); cascade >= 0)
            picked.push_back(cascade);
    }
    EXPECT_EQ(picked, (std::vector<i32>{ 1, 2, 3 }));
    EXPECT_EQ(CSC::RefreshCascade(0b1110u, 0u, 0u), -1);
    EXPECT_EQ(CSC::RefreshCascade(0u, 0u, 4u), -1);
}

TEST(CascadeShadowCacheTest, FarCascadeHoldsAllButOneFrameInN)
{
    u32 drawn = 0;
    for (u64 frame = 0; frame < 12; ++frame)
        drawn += CSC::HoldsFarCascade(frame, 3u) ? 0u : 1u;
    EXPECT_EQ(drawn, 4u);
    EXPECT_FALSE(CSC::HoldsFarCascade(5u, 1u));
    EXPECT_FALSE(CSC::HoldsFarCascade(5u, 0u));
}

// A failed static-layer allocation is retried after 1, 2, 4 ... skipped
// frames, capped, so its error line does not repeat every frame; a success
// tries every frame again.
TEST(CascadeShadowCacheTest, AFailedAllocationIsRetriedWithADoublingPause)
{
    CSC::RetryBackoff backoff;
    std::vector<u32> attempts;
    for (u32 frame = 0; frame < 40; ++frame)
    {
        if (!backoff.ShouldAttempt())
            continue;
        attempts.push_back(frame);
        backoff.Failed();
    }
    EXPECT_EQ(attempts, (std::vector<u32>{ 0, 2, 5, 10, 19, 36 }));

    // The pause stops doubling at kMaxSkip.
    for (u32 i = 0; i < 20; ++i)
        backoff.Failed();
    EXPECT_EQ(backoff.Skip, CSC::RetryBackoff::kMaxSkip);
    u32 skipped = 0;
    while (!backoff.ShouldAttempt())
        ++skipped;
    EXPECT_EQ(skipped, CSC::RetryBackoff::kMaxSkip);

    backoff.Succeeded();
    EXPECT_TRUE(backoff.ShouldAttempt());
    EXPECT_TRUE(backoff.ShouldAttempt());
}

// ---------------------------------------------------------------------------
// A hot-reloaded depth program redraws the static layers (CodeRabbit on #2105).
// A Shader keeps its identity across a reload, so the cache's other inputs
// (texture handles, matrix, casters) cannot see one; ShadowRenderPass
// compares each static-layer program's GetReloadRevision with the last one.
// ---------------------------------------------------------------------------
namespace
{
    // A GL-free depth program whose next reload succeeds or fails on demand,
    // with the revision bookkeeping of a real backend: MarkReloadSucceeded
    // only when the new program went live.
    class ReloadableDepthStub final : public Shader
    {
      public:
        explicit ReloadableDepthStub(std::string name) : m_Name(std::move(name)) {}

        bool NextReloadSucceeds = true;

        void Bind() const override {}
        void Unbind() const override {}
        void SetInt(const std::string&, int) const override {}
        void SetIntArray(const std::string&, int*, u32) const override {}
        void SetFloat(const std::string&, f32) const override {}
        void SetFloat2(const std::string&, const glm::vec2&) const override {}
        void SetFloat3(const std::string&, const glm::vec3&) const override {}
        void SetFloat4(const std::string&, const glm::vec4&) const override {}
        void SetMat4(const std::string&, const glm::mat4&) const override {}
        [[nodiscard]] u32 GetRendererID() const override
        {
            return 1u;
        }
        [[nodiscard]] RHI::ResourceHandle GetRHIHandle() const override
        {
            return {};
        }
        [[nodiscard]] std::string GetName() const override
        {
            return m_Name;
        }
        [[nodiscard]] std::string GetFilePath() const override
        {
            return m_Name;
        }
        bool Reload() override
        {
            if (NextReloadSucceeds)
                MarkReloadSucceeded();
            return NextReloadSucceeds;
        }
        ShaderResourceRegistry* GetResourceRegistry() override
        {
            return nullptr;
        }
        [[nodiscard]] const ShaderResourceRegistry* GetResourceRegistry() const override
        {
            return nullptr;
        }

      private:
        std::string m_Name;
    };

    // A GL-free cull kernel (the virtual-geometry cluster cull, the foliage
    // cull): it picks what a static layer holds, so its reload counts too.
    class ReloadableCullStub final : public ComputeShader
    {
      public:
        bool NextReloadSucceeds = true;

        void Bind() const override {}
        void Unbind() const override {}
        void SetInt(const std::string&, int) const override {}
        void SetUint(const std::string&, u32) const override {}
        void SetIntArray(const std::string&, int*, u32) const override {}
        void SetFloat(const std::string&, f32) const override {}
        void SetFloat2(const std::string&, const glm::vec2&) const override {}
        void SetFloat3(const std::string&, const glm::vec3&) const override {}
        void SetFloat4(const std::string&, const glm::vec4&) const override {}
        void SetMat4(const std::string&, const glm::mat4&) const override {}
        [[nodiscard]] bool IsValid() const override
        {
            return true;
        }
        [[nodiscard]] u32 GetRendererID() const override
        {
            return 2u;
        }
        [[nodiscard]] RHI::ResourceHandle GetRHIHandle() const override
        {
            return {};
        }
        [[nodiscard]] std::string GetName() const override
        {
            return "VirtualClusterCull";
        }
        [[nodiscard]] std::string GetFilePath() const override
        {
            return "VirtualClusterCull";
        }
        bool Reload() override
        {
            if (NextReloadSucceeds)
                MarkReloadSucceeded();
            return NextReloadSucceeds;
        }
    };

    // What ShadowRenderPass::StaticLayerProgramsReloaded reports for one program.
    template<typename Program>
    CSC::ProgramRevision Observed(const Ref<Program>& program)
    {
        return { .Program = static_cast<u64>(reinterpret_cast<std::uintptr_t>(program.Raw())),
                 .Revision = program->GetReloadRevision() };
    }
} // namespace

// The Shader Debugger's Refresh All (ShaderLibrary::ReloadShaders) reloads the
// programs and resets nothing in the shadow pass: the next frame must redraw
// the static layers, once.
TEST(CascadeShadowCacheTest, ARefreshAllReloadRedrawsTheStaticLayersOnce)
{
    ShaderLibrary library;
    auto mesh = Ref<ReloadableDepthStub>::Create("ShadowDepth");
    auto terrain = Ref<ReloadableDepthStub>::Create("Terrain_Depth");
    library.Add("ShadowDepth", mesh);
    library.Add("Terrain_Depth", terrain);

    CSC::StaticProgramRevisions revisions;
    EXPECT_FALSE(revisions.Observe(std::array{ Observed(mesh), Observed(terrain) }));
    EXPECT_FALSE(revisions.Observe(std::array{ Observed(mesh), Observed(terrain) }));

    const RHI::ResourceHandle handleBefore = mesh->GetRHIHandle();
    library.ReloadShaders();
    // The control: what the cache compared before the fix does not move.
    EXPECT_EQ(library.Get("ShadowDepth").Raw(), mesh.Raw());
    EXPECT_EQ(mesh->GetRHIHandle(), handleBefore);
    // Only the revision does.
    EXPECT_EQ(mesh->GetReloadRevision(), 1u);
    EXPECT_TRUE(revisions.Observe(std::array{ Observed(mesh), Observed(terrain) }));
    EXPECT_FALSE(revisions.Observe(std::array{ Observed(mesh), Observed(terrain) }));
}

// A failed reload keeps the previous program (Shader::Reload's contract), so
// the depth in the layers is still that program's: keep them.
TEST(CascadeShadowCacheTest, AFailedReloadKeepsTheStaticLayers)
{
    auto mesh = Ref<ReloadableDepthStub>::Create("ShadowDepth");
    CSC::StaticProgramRevisions revisions;
    EXPECT_FALSE(revisions.Observe(std::array{ Observed(mesh) }));

    mesh->NextReloadSucceeds = false;
    EXPECT_FALSE(mesh->Reload());
    EXPECT_EQ(mesh->GetReloadRevision(), 0u);
    EXPECT_FALSE(revisions.Observe(std::array{ Observed(mesh) }));

    mesh->NextReloadSucceeds = true;
    EXPECT_TRUE(mesh->Reload());
    EXPECT_TRUE(revisions.Observe(std::array{ Observed(mesh) }));
}

// A program absent for some frames (its family cast nothing) keeps its
// record: reloaded while away, it still redraws the layers when it returns.
// A program never seen before drew none of the cached depth.
TEST(CascadeShadowCacheTest, AProgramReloadedWhileAbsentRedrawsWhenItReturns)
{
    auto mesh = Ref<ReloadableDepthStub>::Create("ShadowDepth");
    auto foliage = Ref<ReloadableDepthStub>::Create("Foliage_Depth");
    CSC::StaticProgramRevisions revisions;
    EXPECT_FALSE(revisions.Observe(std::array{ Observed(mesh), Observed(foliage) }));

    EXPECT_TRUE(foliage->Reload());
    const CSC::ProgramRevision absent{};
    EXPECT_FALSE(revisions.Observe(std::array{ Observed(mesh), absent }));
    EXPECT_TRUE(revisions.Observe(std::array{ Observed(mesh), Observed(foliage) }));

    auto voxel = Ref<ReloadableDepthStub>::Create("VoxelDepth");
    EXPECT_TRUE(voxel->Reload());
    EXPECT_FALSE(revisions.Observe(std::array{ Observed(mesh), Observed(foliage), Observed(voxel) }));
    EXPECT_EQ(revisions.Num(), 3);

    // DropCascadeCache forgets them; the layers are invalid then anyway.
    revisions.Clear();
    EXPECT_EQ(revisions.Num(), 0);
    EXPECT_TRUE(mesh->Reload());
    EXPECT_FALSE(revisions.Observe(std::array{ Observed(mesh) }));
}

// A cull kernel's reload changes which casters a static layer holds (the
// virtual cut, the surviving plants) without touching any draw program.
TEST(CascadeShadowCacheTest, AReloadedCullKernelRedrawsTheStaticLayers)
{
    auto mesh = Ref<ReloadableDepthStub>::Create("ShadowDepth");
    auto cull = Ref<ReloadableCullStub>::Create();
    CSC::StaticProgramRevisions revisions;
    EXPECT_FALSE(revisions.Observe(std::array{ Observed(mesh), Observed(cull) }));

    cull->NextReloadSucceeds = false;
    EXPECT_FALSE(cull->Reload());
    EXPECT_FALSE(revisions.Observe(std::array{ Observed(mesh), Observed(cull) }));

    cull->NextReloadSucceeds = true;
    EXPECT_TRUE(cull->Reload());
    EXPECT_EQ(cull->GetReloadRevision(), 1u);
    EXPECT_TRUE(revisions.Observe(std::array{ Observed(mesh), Observed(cull) }));
    EXPECT_FALSE(revisions.Observe(std::array{ Observed(mesh), Observed(cull) }));
}
