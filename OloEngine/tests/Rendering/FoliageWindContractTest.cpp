// OLO_TEST_LAYER: L1
#include "OloEnginePCH.h"
#include "OloEngine/Terrain/Foliage/FoliageWind.h"
#include "OloEngine/Terrain/Foliage/FoliageWindUniforms.h"
#include "OloEngine/Terrain/Foliage/FoliageInstanceRegistry.h"
#include <gtest/gtest.h>
#include <glm/gtx/component_wise.hpp>
#include <limits>

namespace OloEngine::Tests
{
    TEST(FoliageWindContract, BoundsCoverCappedFieldAndHierarchicalModes)
    {
        for (f32 strength : { 0.0f, 0.3f, 2.0f, 20.0f })
        {
            for (f32 branch : { 0.0f, 0.5f, 1.0f })
            {
                for (f32 leaf : { 0.0f, 0.5f, 1.0f })
                {
                    const auto weights = SanitizeFoliageWind(0.5f, branch, leaf);
                    FoliageBoundsProfile profile;
                    profile.m_WindDisplacement = FoliageWindMaximumDisplacement(strength, weights);
                    const auto box = FoliageInstanceBounds({ 10.0f, 2.0f, -3.0f }, 2.0f, 4.0f, profile);
                    // Triangle inequality for independent, adversarial phases.
                    // The trunk's bend at the tip (h = 1) of a plant half stiff:
                    // mix(1, 1 / (1 + 4 * 0.5), 0.5).
                    const f32 extent = strength * (2.0f * (2.0f / 3.0f) + std::sqrt(1.25f) * (0.3f * branch + 0.13f * leaf));
                    EXPECT_LE(10.0f + 1.0f + extent, box.Max.x + 1e-5f);
                    EXPECT_GE(2.0f - extent, box.Min.y - 1e-5f);
                    EXPECT_LE(10.0f + extent, box.Max.y + 1e-5f);
                    EXPECT_GE(-3.0f - 1.0f - extent, box.Min.z - 1e-5f);
                }
            }
        }
    }

    TEST(FoliageWindContract, ObliqueImpostorCornersStayInsideBounds)
    {
        constexpr f32 radius = 2.0f;
        const f32 extent = FoliageImpostorBoundsRadius(radius);
        for (f32 yaw : { 0.0f, 0.4f, 0.8f, 1.2f })
        {
            for (f32 pitch : { -0.7f, 0.0f, 0.7f })
            {
                const glm::vec3 z(std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw));
                const auto x = glm::normalize(glm::cross(glm::vec3(0, 1, 0), z));
                const auto y = glm::cross(z, x);
                for (f32 sx : { -1.0f, 1.0f })
                    for (f32 sy : { -1.0f, 1.0f })
                    {
                        const auto corner = radius * (sx * x + sy * y);
                        EXPECT_LE(glm::compMax(glm::abs(corner)), extent + 1e-5f);
                    }
            }
        }
        // One model (#1502): a flat layer's trunk is bounded like any other.
        EXPECT_FLOAT_EQ(FoliageWindMaximumDisplacement(1.0f, glm::vec4(0)), 2.0f);
    }

    // The bound must hold along the whole plant for every stiffness, or a
    // swaying plant leaves the box that decides whether it is drawn.
    TEST(FoliageWindContract, TheTipBendIsTheLargestAlongThePlant)
    {
        f32 previous = 2.0f;
        for (f32 stiffness = 0.0f; stiffness <= 1.0f; stiffness += 0.05f)
        {
            const f32 tip = FoliageWindTipBend(stiffness);
            for (f32 h = 0.0f; h <= 1.0f; h += 0.05f)
                EXPECT_LE(glm::mix(h, h * h / (1.0f + 4.0f * stiffness), stiffness), tip + 1e-6f) << stiffness << " at " << h;
            EXPECT_LT(tip, previous) << "a stiffer plant bends less";
            previous = tip;
        }
    }

    // Far plants stop evaluating the wind (#2094), but only where nobody can
    // see it: the sway that is dropped covers half a pixel at most.
    TEST(FoliageWindContract, TheWindStopsWhereItsLargestSwayIsBelowHalfAPixel)
    {
        const auto weights = SanitizeFoliageWind(0.85f, 0.0f, 0.0f);
        const f32 pixelsPerMetre = 0.5f * 1080.0f / std::tan(glm::radians(22.5f));
        for (const f32 peak : { 0.5f, 8.0f, 60.0f })
        {
            const f32 displacement = FoliageWindCurrentDisplacement(0.35f, weights, true, peak);
            const f32 reach = ComputeFoliageWindReach(displacement, pixelsPerMetre);
            ASSERT_GT(reach, 0.0f);
            EXPECT_NEAR(displacement * pixelsPerMetre / reach, kFoliageWindInvisiblePixels, 1e-4f);
            EXPECT_LE(displacement, FoliageWindMaximumDisplacement(0.35f, weights) + 1e-6f);
            // Zooming in carries the reach out with it.
            EXPECT_NEAR(ComputeFoliageWindReach(displacement, 2.0f * pixelsPerMetre), 2.0f * reach, 1e-2f);
        }
        // No distance shrinks a plant in an orthographic view, so none stops.
        EXPECT_FLOAT_EQ(ComputeFoliageWindReach(0.1f, 0.0f), 0.0f);
        // A layer that does not sway stops everywhere; 0 would mean never.
        EXPECT_GT(ComputeFoliageWindReach(0.0f, pixelsPerMetre), 0.0f);
        EXPECT_LT(ComputeFoliageWindReach(0.0f, pixelsPerMetre), 0.01f);
        // Still air sways too.
        EXPECT_GT(FoliageWindCurrentDisplacement(0.35f, weights, false, 0.0f), 0.0f);
    }

    TEST(FoliageWindContract, WindEditsPublishUpdatedBoundsWithoutRephasingIdentity)
    {
        FoliageInstanceRegistry registry;
        FoliageLayer layer;
        FoliageBoundsProfile profile;
        FoliageInstanceData row{};
        row.PositionScale = { 1.0f, 0.0f, 1.0f, 1.0f };
        row.RotationHeight.y = 2.0f;
        const auto generate = [&]()
        {
            registry.BeginGeneration({ layer });
            registry.BeginLayer(0, layer, 1236, 1.0f, 16.0f, 16.0f, FoliageRepresentation::MeshCard, false, profile);
            registry.AddInstance(1, 1, row, 0);
            registry.EndLayer();
            registry.EndGeneration();
        };
        generate();
        const auto id = registry.GetRecords()[0].m_Id;
        const auto initial = registry.GetGeneration();
        profile.m_WindDisplacement = 5.0f;
        generate();
        EXPECT_GT(registry.GetGeneration(), initial);
        EXPECT_EQ(registry.GetRecords()[0].m_Id, id);
        EXPECT_FLOAT_EQ(registry.GetRecords()[0].m_LocalBounds.Min.x, -4.5f);
        const auto boundsGeneration = registry.GetGeneration();
        layer.WindStiffness = 0.5f; // changes deformation without changing the conservative envelope
        generate();
        EXPECT_GT(registry.GetGeneration(), boundsGeneration);
        EXPECT_EQ(registry.GetRecords()[0].m_Id, id);
    }

    TEST(FoliageWindContract, IdentityPhaseIsStableAndDesynchronised)
    {
        for (u64 id = 1; id < 1000; ++id)
        {
            const auto phase = FoliageWindPhase(id);
            EXPECT_TRUE(Math::BitwiseEqual(phase, FoliageWindPhase(id)));
            EXPECT_GE(phase, 0.0f);
            EXPECT_LT(phase, 6.2831853f);
            EXPECT_GT(std::abs(phase - FoliageWindPhase(id + 1)), 1e-6f);
        }
    }

    TEST(FoliageWindContract, PauseResetAndRegenerationSeedHistoryOnce)
    {
        FoliageWindHistory history;
        history.Advance(4.0f, 3.0f);
        EXPECT_FLOAT_EQ(history.PreviousTime, 4.0f);
        history.Advance(5.0f, 4.0f);
        EXPECT_FLOAT_EQ(history.PreviousTime, 4.0f);
        history.Advance(5.0f, 5.0f);
        EXPECT_FLOAT_EQ(history.PreviousTime, history.Time);
        history.Advance(0.0f, 5.0f);
        EXPECT_FLOAT_EQ(history.PreviousTime, 0.0f);
        history.Reset();
        history.Advance(6.0f, 5.0f);
        EXPECT_FLOAT_EQ(history.PreviousTime, 6.0f);
        history.Advance(7.0f, 6.0f);
        EXPECT_FLOAT_EQ(history.PreviousTime, 6.0f);
    }

    TEST(FoliageWindContract, InvalidWeightsCannotReachShaderOrBounds)
    {
        const auto weights = SanitizeFoliageWind(std::numeric_limits<f32>::quiet_NaN(), -2.0f, 8.0f);
        EXPECT_FLOAT_EQ(weights.x, 0.0f);
        EXPECT_FLOAT_EQ(weights.y, 0.0f);
        EXPECT_FLOAT_EQ(weights.z, 1.0f);
        for (const f32 invalid : { std::numeric_limits<f32>::quiet_NaN(),
                                   std::numeric_limits<f32>::infinity(),
                                   -std::numeric_limits<f32>::infinity() })
        {
            const auto sanitized = SanitizeFoliageWind(invalid, invalid, invalid);
            EXPECT_FLOAT_EQ(sanitized.x, 0.0f);
            EXPECT_FLOAT_EQ(sanitized.y, 0.0f);
            EXPECT_FLOAT_EQ(sanitized.z, 0.0f);
        }
    }

    // The previous eye shares its vector with the layer's ViewDistance (#2204).
    // At 0 the solid fade would shrink every plant to nothing.
    TEST(FoliageWindContract, TheReachLeavesTheLanesOfTheFarFadeAlone)
    {
        ShaderBindingLayout::FoliageUBO ubo{};
        ubo.WindStrength = 0.35f;
        ubo.WindDirection = { 1.0f, 0.0f, 0.0f, 6.0f };
        ubo.WindGust = { 1.5f, 0.13f, -1.0f, -1.0f };
        ubo.WindFlags.w = 1.0f;
        ubo.MeshViewPos.w = 2200.0f;
        ubo.PrevMeshViewPos.w = 3000.0f;
        ApplyFoliageWindReach(ubo, glm::mat4(1.0f));
        EXPECT_GE(ubo.WindGust.z, 0.0f) << "no reach was written, so this shows nothing";
        EXPECT_GE(ubo.WindGust.w, 0.0f);
        EXPECT_FLOAT_EQ(ubo.WindGust.x, 1.5f);
        EXPECT_FLOAT_EQ(ubo.WindGust.y, 0.13f);
        EXPECT_FLOAT_EQ(ubo.MeshViewPos.w, 2200.0f);
        EXPECT_FLOAT_EQ(ubo.PrevMeshViewPos.w, 3000.0f);
    }
} // namespace OloEngine::Tests
