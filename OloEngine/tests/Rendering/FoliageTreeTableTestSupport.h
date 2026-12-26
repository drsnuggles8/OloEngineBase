#pragma once

#include "OloEngine/Terrain/Foliage/FoliageGeneration.h"
#include "OloEngine/Terrain/Foliage/FoliageTreeTable.h"

#include <cmath>
#include <utility>

// A forest through the production generation path, for the tests of its tree table (#2092).
namespace OloEngine::Tests
{
    struct TreeTableForest
    {
        TArray<FoliageLayer> Layers;
        FoliagePlacement::MaskSnapshot Masks;
        f32 Extent = 512.0f;
        f32 HeightScale = 120.0f;
        // Added to every height sample: a sculpt that lifts the whole field.
        f32 Lift = 0.0f;

        static constexpr u32 kResolution = 129;

        [[nodiscard]] TArray<f32> Heights() const
        {
            TArray<f32> heights;
            for (u32 z = 0; z < kResolution; ++z)
                for (u32 x = 0; x < kResolution; ++x)
                    heights.Add(0.4f + 0.2f * std::sin(static_cast<f32>(x) * 0.09f) * std::cos(static_cast<f32>(z) * 0.07f) +
                                Lift / HeightScale);
            return heights;
        }

        [[nodiscard]] static FoliageBoundsProfile Profile()
        {
            FoliageBoundsProfile profile;
            profile.m_HalfExtentXZHeightScaled = 0.3f;
            profile.m_MinY = -0.05f;
            profile.m_MaxY = 1.1f;
            profile.m_WindDisplacement = 0.4f;
            return profile;
        }

        [[nodiscard]] Ref<FFoliageGenerationPayload> Build(const Ref<FFoliageCanonicalState>& previous = {}) const
        {
            auto input = Ref<FFoliageGenerationInput>::Create();
            input->Layers = Layers;
            input->Masks = Masks;
            input->Heights = Heights();
            input->Resolution = kResolution;
            input->WorldSizeX = Extent;
            input->WorldSizeZ = Extent;
            input->HeightScale = HeightScale;
            input->Previous = previous;
            input->Specs.SetNum(Layers.Num());
            for (auto& spec : input->Specs)
                spec.BoundsProfile = Profile();
            return PrepareFoliageGeneration(input);
        }
    };

    [[nodiscard]] inline FoliageLayer TreeTableLayer(const char* name, f32 density)
    {
        FoliageLayer layer;
        layer.Name = name;
        layer.Density = density;
        layer.MinHeight = 9.0f;
        layer.MaxHeight = 24.0f;
        layer.MinScale = 0.8f;
        layer.MaxScale = 1.2f;
        layer.MaxSlopeAngle = 80.0f;
        layer.BaseColor = { 0.9f, 0.5f, 0.25f };
        return layer;
    }
} // namespace OloEngine::Tests
