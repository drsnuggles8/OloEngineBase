// OLO_TEST_LAYER: L1
#include "OloEnginePCH.h"
#include "OloEngine/Renderer/RayTracing/RayTracingDemand.h"

#include <gtest/gtest.h>

#include <set>
#include <string>
#include <utility>

namespace OloEngine::Tests
{
    using RayTracing::Consumer;
    using RayTracing::Demand;
    using RayTracing::DemandFromTechniques;

    namespace
    {
        [[nodiscard]] Demand Of(Consumer consumer)
        {
            Demand demand;
            demand.Add(consumer);
            return demand;
        }
    } // namespace

    // #2167: every ray-traced technique asks for the scene and no raster one
    // does. A technique added to the budget's list has to be sorted here.
    TEST(RayTracingDemand, EveryTechniqueThatTracesIsAConsumerAndNoOtherIs)
    {
        EXPECT_FALSE(DemandFromTechniques(0u).Any());
        const std::pair<MemoryTechnique, Consumer> tracing[] = {
            { MemoryTechnique::ReSTIRGI, Consumer::ReSTIRGI },
            { MemoryTechnique::ReSTIRDI, Consumer::ReSTIRDI },
            { MemoryTechnique::ReSTIRPT, Consumer::ReSTIRPT },
            { MemoryTechnique::RayTracedReflections, Consumer::RayTracedReflections },
            { MemoryTechnique::RayTracedShadows, Consumer::RayTracedShadows },
            { MemoryTechnique::PathTracer, Consumer::PathTracer },
        };
        u32 classified = 0u;
        for (const auto& [technique, consumer] : tracing)
        {
            const u32 bit = MemoryTechniqueBit(technique);
            EXPECT_EQ(DemandFromTechniques(bit), Of(consumer)) << RayTracing::ToString(consumer);
            classified |= bit;
        }
        for (const auto raster : { MemoryTechnique::SSGI, MemoryTechnique::SSR, MemoryTechnique::MotionBlur,
                                   MemoryTechnique::DepthOfField, MemoryTechnique::Bloom })
        {
            const u32 bit = MemoryTechniqueBit(raster);
            EXPECT_FALSE(DemandFromTechniques(bit).Any()) << static_cast<u32>(raster);
            classified |= bit;
        }
        EXPECT_EQ(classified, (1u << kMemoryTechniqueCount) - 1u) << "a new technique is neither tracing nor raster";
    }

    // The vegetation and groom proxies feed only the armed RT shadow tier and RT
    // reflections (#1259): a light that asks for traced shadows on a frame whose
    // shadow technique is the raster one builds nothing.
    TEST(RayTracingDemand, VegetationAndCoatsNeedAConsumerThatReadsThem)
    {
        EXPECT_TRUE(Of(Consumer::RayTracedShadows).WantsVegetationAndCoats(true));
        EXPECT_FALSE(Of(Consumer::RayTracedShadows).WantsVegetationAndCoats(false)) << "armed, but no light asks";
        EXPECT_TRUE(Of(Consumer::RayTracedReflections).WantsVegetationAndCoats(false));
        // Lights ask and the tier is not armed: the acceptance scene's Deferred
        // cell, which built proxies for nothing.
        EXPECT_FALSE(Demand{}.WantsVegetationAndCoats(true));
        for (const auto other : { Consumer::ReSTIRDI, Consumer::ReSTIRGI, Consumer::ReSTIRPT, Consumer::PathTracer,
                                  Consumer::Probe, Consumer::Explicit })
        {
            EXPECT_TRUE(Of(other).Any());
            EXPECT_FALSE(Of(other).WantsVegetationAndCoats(true)) << RayTracing::ToString(other);
        }
    }

    TEST(RayTracingDemand, EveryConsumerHasItsOwnName)
    {
        std::set<std::string> names;
        for (u32 i = 0; i < static_cast<u32>(Consumer::COUNT); ++i)
            names.emplace(RayTracing::ToString(static_cast<Consumer>(i)));
        EXPECT_EQ(names.size(), static_cast<sizet>(Consumer::COUNT));
        EXPECT_FALSE(names.contains("Unknown"));
    }
} // namespace OloEngine::Tests
