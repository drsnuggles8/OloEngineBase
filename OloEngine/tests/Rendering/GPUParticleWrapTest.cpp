// OLO_TEST_LAYER: shaderpipe
// Particle_Simulate.comp's wrap volume (#2281): with no time passing a particle inside keeps its
// position to the bit, one outside comes in on the opposite side by whole periods, and the previous
// position goes with it, so neither writes a motion vector.

#include "OloEnginePCH.h"

#include <gtest/gtest.h>

#include "OloEngine/Particle/GPUParticleData.h"
#include "OloEngine/Particle/GPUParticleSystem.h"
#include "OloEngine/Precipitation/PrecipitationView.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "PropertyTests/RenderPropertyTest.h"

#include <array>
#include <vector>

namespace OloEngine::Tests
{
    TEST(GPUParticleWrapTest, AParticleThatLeavesTheVolumeComesInOnTheOtherSide)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        constexpr u32 kCount = 256;
        GPUParticleSystem system(kCount);
        ASSERT_TRUE(system.IsInitialized());

        const glm::vec3 low(-10.0f, 100.0f, 7.0f);
        const glm::vec3 size(20.0f, 64.0f, 32.0f);
        struct Case
        {
            glm::vec3 At;
            glm::vec3 Expected;
        };
        const std::array cases{
            Case{ { 3.3f, 121.7f, 20.1f }, { 3.3f, 121.7f, 20.1f } },   // inside
            Case{ { 10.5f, 121.0f, 20.0f }, { -9.5f, 121.0f, 20.0f } }, // out at the high side
            Case{ { 0.0f, 99.0f, 20.0f }, { 0.0f, 163.0f, 20.0f } },    // and at the low one
            Case{ { 0.0f, 121.0f, 111.0f }, { 0.0f, 121.0f, 15.0f } },  // three volumes away
        };
        std::vector<GPUParticle> particles(kCount);
        for (sizet i = 0; i < cases.size(); ++i)
        {
            particles[i].PositionLifetime = glm::vec4(cases[i].At, 5.0f);
            particles[i].VelocityMaxLifetime = glm::vec4(1.0f, -6.0f, 0.0f, 5.0f);
            particles[i].Misc.z = 1.0f;
        }
        Ref<StorageBuffer> buffer = system.GetParticleSSBO();
        const auto bytes = static_cast<u32>(particles.size() * sizeof(GPUParticle));
        buffer->SetData(particles.data(), bytes, 0);

        GPUSimParams still{};
        still.EnableWrap = 1;
        still.WrapMin = low;
        still.WrapSize = size;
        system.Simulate(still);

        std::vector<GPUParticle> after(kCount);
        buffer->GetData(after.data(), bytes, 0);
        // Position, then rotation and size.
        std::vector<std::array<glm::vec4, 2>> before(kCount);
        system.GetPrevPositionSSBO()->GetData(before.data(), static_cast<u32>(before.size() * sizeof(before[0])), 0);
        for (sizet i = 0; i < cases.size(); ++i)
        {
            for (i32 axis = 0; axis < 3; ++axis)
            {
                EXPECT_FLOAT_EQ(after[i].PositionLifetime[axis], cases[i].Expected[axis]) << "case " << i << ", axis " << axis;
                EXPECT_FLOAT_EQ(before[i][0][axis], cases[i].Expected[axis]) << "case " << i << ", axis " << axis;
            }
            EXPECT_FLOAT_EQ(after[i].PositionLifetime.w, 5.0f) << "nothing ages";
            EXPECT_FLOAT_EQ(after[i].VelocityMaxLifetime.y, -6.0f) << "it goes on as it was when time does";
        }
    }

    // Carried along with a camera that tilts (PrecipitationCarry) and wrapped in the same step: the
    // camera before saw it where the same carrying leads to where it is now.
    TEST(GPUParticleWrapTest, AParticleCarriedOverTheEdgeHasThePreviousPositionThatLeadsToIt)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        constexpr u32 kCount = 256;
        GPUParticleSystem system(kCount);
        ASSERT_TRUE(system.IsInitialized());

        PrecipitationCarry carry;
        carry.From = { 0.0f, 50.0f, 0.0f };
        carry.To = { 0.0f, 51.0f, 2.0f };
        carry.Turn = glm::angleAxis(glm::radians(5.0f), glm::vec3(1.0f, 0.0f, 0.0f));
        const std::array places{ glm::vec3(0.0f, 50.0f, -10.0f), glm::vec3(0.0f, 50.0f, -80.0f), glm::vec3(3.0f, 127.0f, 5.0f) };
        std::vector<GPUParticle> particles(kCount);
        for (sizet i = 0; i < places.size(); ++i)
        {
            particles[i].PositionLifetime = glm::vec4(places[i], 5.0f);
            particles[i].VelocityMaxLifetime = glm::vec4(0.0f, 0.0f, 0.0f, 5.0f);
            particles[i].Misc.z = 1.0f;
        }
        Ref<StorageBuffer> buffer = system.GetParticleSSBO();
        const auto bytes = static_cast<u32>(particles.size() * sizeof(GPUParticle));
        buffer->SetData(particles.data(), bytes, 0);

        GPUSimParams still{};
        still.EnableWrap = 1;
        still.WrapSize = glm::vec3(150.0f);
        still.WrapMin = carry.To - 0.5f * still.WrapSize;
        still.CarryFrom = carry.From;
        still.CarryTo = carry.To;
        still.CarryTurn = glm::vec4(carry.Turn.x, carry.Turn.y, carry.Turn.z, carry.Turn.w);
        system.Simulate(still);

        std::vector<GPUParticle> after(kCount);
        buffer->GetData(after.data(), bytes, 0);
        std::vector<std::array<glm::vec4, 2>> before(kCount);
        system.GetPrevPositionSSBO()->GetData(before.data(), static_cast<u32>(before.size() * sizeof(before[0])), 0);
        u32 wrapped = 0;
        for (sizet i = 0; i < places.size(); ++i)
        {
            const glm::vec3 now(after[i].PositionLifetime);
            wrapped += glm::distance(now, carry.Apply(places[i])) > 100.0f ? 1u : 0u;
            EXPECT_NEAR(glm::distance(carry.Apply(glm::vec3(before[i][0])), now), 0.0f, 1e-3f) << "place " << i;
        }
        EXPECT_EQ(wrapped, 2u) << "control: two of them leave the volume";
    }
} // namespace OloEngine::Tests
