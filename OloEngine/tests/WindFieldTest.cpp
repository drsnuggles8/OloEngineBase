// OLO_TEST_LAYER: L1
#include "OloEnginePCH.h"
#include "OloEngine/Wind/WindField.h"
#include "OloEngine/Wind/WindSystem.h"

#include <gtest/gtest.h>

#include <glm/glm.hpp>

namespace OloEngine::Tests
{
    namespace
    {
        WindSettings Gusty(f32 strength)
        {
            WindSettings settings;
            settings.Enabled = true;
            settings.Direction = { 3.0f, 0.0f, 4.0f }; // not unit length
            settings.Speed = 6.0f;
            settings.GustStrength = strength;
            settings.GustFrequency = 0.1f;
            return settings;
        }
    } // namespace

    // A gust is a front that crosses the scene with the wind: what blows here
    // now blows further downwind later. It used to travel upwind.
    TEST(WindField, AGustTravelsDownwind)
    {
        const auto settings = Gusty(0.6f);
        const glm::vec3 here{ 40.0f, 2.0f, -15.0f };
        const f32 frontSpeed = settings.GustFrequency / WindField::FrequencyForFrontSpeed(1.0f);
        ASSERT_GT(frontSpeed, 1.0f);
        const glm::vec3 downwind = here + glm::vec3(0.6f, 0.0f, 0.8f) * (frontSpeed * 2.0f);
        const auto now = WindField::From(settings, 3.0f);
        const auto later = WindField::From(settings, 5.0f);
        EXPECT_NEAR(glm::length(later.VelocityAt(downwind)), glm::length(now.VelocityAt(here)), 1e-3f);
        EXPECT_GT(glm::distance(later.VelocityAt(here), now.VelocityAt(here)), 0.5f) << "the gust stood still";
        EXPECT_LT(glm::distance(WindSystem::GetWindAtPoint(settings, here, 3.0f), now.VelocityAt(here)), 1e-6f)
            << "physics reads another formula";
    }

    TEST(WindField, AStrongGustLullsAndNeverReversesTheWind)
    {
        const auto field = WindField::From(Gusty(3.0f), 0.0f);
        f32 strongest = 0.0f;
        u32 calm = 0;
        for (u32 metre = 0; metre < 252; ++metre)
        {
            const auto velocity = field.VelocityAt(field.Direction * static_cast<f32>(metre));
            const f32 along = glm::dot(velocity, field.Direction);
            EXPECT_GE(along, 0.0f);
            EXPECT_NEAR(glm::length(velocity), along, 1e-4f) << "the gust turned the wind";
            strongest = std::max(strongest, along);
            calm += along < 1e-4f ? 1u : 0u;
        }
        EXPECT_NEAR(strongest, field.PeakSpeed(), 0.05f);
        EXPECT_FLOAT_EQ(field.PeakSpeed(), 24.0f);
        EXPECT_GT(calm, 20u);
    }

    TEST(WindField, AbsoluteCoordinatesReadTheSameWindAsWorldOnes)
    {
        auto absolute = WindField::From(Gusty(0.6f), 7.0f);
        const glm::vec3 world{ 12.0f, 3.0f, 90.0f };
        const glm::vec3 origin{ 4096.0f, 0.0f, -2048.0f };
        const auto expected = absolute.VelocityAt(world);
        EXPECT_GT(glm::distance(absolute.VelocityAt(world + origin), expected), 1e-3f);
        absolute.Origin = origin;
        EXPECT_LT(glm::distance(absolute.VelocityAt(world + origin), expected), 1e-4f);
    }

    TEST(WindField, NoWindBlowsWhileItIsOffAndABadDirectionStillHasOne)
    {
        auto settings = Gusty(0.6f);
        settings.Enabled = false;
        EXPECT_LT(glm::length(WindField::From(settings, 1.0f).VelocityAt(glm::vec3(5.0f))), 1e-6f);
        settings.Enabled = true;
        settings.Direction = glm::vec3(0.0f);
        EXPECT_FLOAT_EQ(glm::length(WindField::From(settings, 1.0f).Direction), 1.0f);
    }
} // namespace OloEngine::Tests
