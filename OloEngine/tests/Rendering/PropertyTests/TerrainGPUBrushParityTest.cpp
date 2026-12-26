// OLO_TEST_LAYER: L3
//
// GPU terrain authoring brush, undo ring, and the CPU/GPU height sync point
// (issue #716). Drives the REAL kernels on a live GL 4.6 context and SKIPs
// cleanly without one.
//
// The oracle is the CPU brush that shipped before this change. That is the point
// of the exercise: moving a per-texel loop into a compute kernel is a
// transliteration, and the way transliterations fail is not "it does nothing" —
// it is that the two halves agree on the FUNCTION and disagree about which SPACE
// its arguments live in (docs/agent-rules/cpu-gpu-surface-parity.md). A brush
// radius measured in texels instead of world units, or a falloff distance taken
// before the world-size scale, produces a perfectly plausible round dab that is
// the wrong size — and on a square terrain with equal world sizes it is even the
// RIGHT size, which is why the parity cases below deliberately use a NON-SQUARE
// world (WorldSizeX != WorldSizeZ). That asymmetry is the only thing separating a
// correct implementation from the most likely wrong one.
//
// The sync-point tests cover the other half of the issue: with the GPU
// authoritative, a CPU consumer that reads a stale mirror gets a terrain that
// looks right and gameplay that disagrees with it. Those failures are silent, so
// they are asserted directly rather than inferred from a rendered frame.

#include "OloEnginePCH.h"
#include <span>
#include "OloEngine/Containers/Array.h"

#include "RenderPropertyTest.h"
#include "RendererAttachedTest.h"
#include "Panels/TerrainEditorPanel.h"
#include "UndoRedo/EditorCommand.h"
#include "UndoRedo/SpecializedCommands.h"

#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Terrain/TerrainChunkManager.h"
#include "OloEngine/Terrain/Editor/TerrainBrush.h"
#include "OloEngine/Terrain/Editor/TerrainErosion.h"
#include "OloEngine/Terrain/Editor/TerrainGPUBrush.h"
#include "OloEngine/Terrain/Editor/TerrainPaintBrush.h"
#include "OloEngine/Terrain/Editor/TerrainTextureUndoStack.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainLayer.h"
#include "OloEngine/Terrain/TerrainMaterial.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using namespace OloEngine;
using namespace OloEngine::Tests;

namespace
{
    constexpr u32 kResolution = 129;

    // Deliberately NOT square. A brush is a circle in WORLD space, so on this
    // terrain it is an ellipse in texel space; an implementation that measured the
    // radius in texels would produce a circle here and pass on a square terrain.
    constexpr f32 kWorldSizeX = 256.0f;
    constexpr f32 kWorldSizeZ = 160.0f;
    constexpr f32 kHeightScale = 64.0f;

    // A field with structure in both axes, so a Smooth pass has something to
    // average and a transposed index would not cancel out.
    TArray<f32> MakeTestField()
    {
        TArray<f32> heights(static_cast<sizet>(kResolution) * kResolution);
        for (u32 z = 0; z < kResolution; ++z)
        {
            for (u32 x = 0; x < kResolution; ++x)
            {
                const f32 fx = static_cast<f32>(x) / static_cast<f32>(kResolution - 1);
                const f32 fz = static_cast<f32>(z) / static_cast<f32>(kResolution - 1);
                const f32 v = 0.35f + 0.2f * std::sin(fx * 11.0f) * std::cos(fz * 7.0f) + 0.15f * fz;
                heights[static_cast<sizet>(z) * kResolution + x] = std::clamp(v, 0.0f, 1.0f);
            }
        }
        return heights;
    }

    Ref<TerrainData> MakeTerrain()
    {
        Ref<TerrainData> data = Ref<TerrainData>::Create();
        data->SetHeights(kResolution, MakeTestField());
        return data;
    }

    // Largest absolute difference between two height fields, and where it is.
    struct FieldDiff
    {
        f32 MaxAbs = 0.0f;
        sizet Index = 0;
    };

    FieldDiff CompareFields(const TArray<f32>& a, const TArray<f32>& b)
    {
        FieldDiff diff;
        const sizet n = std::min(a.Num(), b.Num());
        for (sizet i = 0; i < n; ++i)
        {
            const f32 d = std::abs(a[i] - b[i]);
            if (d > diff.MaxAbs)
            {
                diff.MaxAbs = d;
                diff.Index = i;
            }
        }
        return diff;
    }

    // Number of texels that actually moved, so a "parity" pass cannot be satisfied
    // by two implementations that both did nothing.
    u32 CountChanged(const TArray<f32>& before, const TArray<f32>& after)
    {
        u32 changed = 0;
        const sizet n = std::min(before.Num(), after.Num());
        for (sizet i = 0; i < n; ++i)
        {
            if (std::abs(after[i] - before[i]) > 1e-6f)
                ++changed;
        }
        return changed;
    }

    Ref<TerrainMaterial> MakeMaterial(u32 layerCount)
    {
        Ref<TerrainMaterial> material = Ref<TerrainMaterial>::Create();
        for (u32 i = 0; i < layerCount; ++i)
        {
            TerrainLayer layer;
            layer.Name = "Layer" + std::to_string(i);
            material->AddLayer(layer);
        }
        material->InitializeCPUSplatmaps(kResolution);
        return material;
    }
} // namespace

// -----------------------------------------------------------------------------
// Brush parity — the GPU kernel against the CPU brush it replaces
// -----------------------------------------------------------------------------

class TerrainGPUBrushParity : public ::testing::TestWithParam<TerrainBrushTool>
{
};

class ParentedTerrainBrush : public RendererAttachedTest
{
    void BuildScene() override {}
    bool RunsInVulkanProcess() const override
    {
        return true;
    }
};

TEST_F(ParentedTerrainBrush, SnapshotReadbackAndUndoRebuildTheCurrentFramesMipChain)
{
    OLO_ENSURE_GPU_OR_SKIP();
    auto original = Ref<TerrainData>::Create();
    auto edited = Ref<TerrainData>::Create();
    original->CreateFlat(8, 0.25f);
    edited->CreateFlat(8, 0.75f);
    TerrainTextureUndoStack stack;
    const auto live = edited->GetGPUHeightmap();
    ASSERT_EQ(live->GetMipLevelCount(), 4u);

    RunInFrame([&]
               {
                   const auto before = stack.Capture(original->GetGPUHeightmap(), 0, 0, 8, 8);
                   ASSERT_NE(before, TerrainTextureUndoStack::kInvalidSnapshot);
                   ASSERT_NE(stack.Capture(live, 0, 0, 8, 8), TerrainTextureUndoStack::kInvalidSnapshot);
                   // Erosion settlement reads back level zero after the copy used
                   // it as a source, then undo uses it as the destination.
                   TArray64<u8> bytes;
                   ASSERT_TRUE(live->GetData(bytes));
                   ASSERT_EQ(bytes.Num(), 8u * 8u * sizeof(f32));
                   f32 height = 0.0f;
                   std::memcpy(&height, bytes.GetData(), sizeof(height));
                   EXPECT_FLOAT_EQ(height, 0.75f);
                   ASSERT_TRUE(stack.Restore(before, live));
                   ASSERT_TRUE(live->GetData(bytes, 3u));
                   ASSERT_EQ(bytes.Num(), sizeof(f32));
                   std::memcpy(&height, bytes.GetData(), sizeof(height));
                   EXPECT_FLOAT_EQ(height, 0.25f) << "the restored mip chain must observe this frame's level-zero copy"; });
}

TEST_F(ParentedTerrainBrush, OnePickOwnsTheDabsAndUndoAcrossOverlappingTerrains)
{
    OLO_ENSURE_GPU_OR_SKIP();
    Entity upper = GetScene().CreateEntity("Picked upper field");
    Entity lower = GetScene().CreateEntity("Lower field");
    upper.GetComponent<TransformComponent>().Translation.y = 2;
    auto prepare = [](Entity e, u32 resolution, bool tessellates, u32 layerCount)
    {
        auto& terrain = e.AddComponent<TerrainComponent>();
        terrain.m_WorldSizeX = terrain.m_WorldSizeZ = 64;
        terrain.m_HeightScale = 8;
        terrain.m_TessellationEnabled = tessellates;
        terrain.m_TerrainData = Ref<TerrainData>::Create();
        terrain.m_TerrainData->CreateFlat(resolution, 0.25f);
        terrain.m_ChunkManager = Ref<TerrainChunkManager>::Create();
        terrain.m_ChunkManager->GenerateAllChunks(*terrain.m_TerrainData, 64, 64, 8);
        terrain.m_Material = Ref<TerrainMaterial>::Create();
        for (u32 layer = 0; layer < layerCount; ++layer)
            terrain.m_Material->AddLayer(TerrainLayer{});
        terrain.m_Material->InitializeCPUSplatmaps(resolution);
        auto& splat = terrain.m_Material->GetSplatmapData(0);
        for (i32 i = 0; i < splat.Num(); i += 4)
        {
            splat[i] = 0;
            splat[i + 1] = 255;
        }
        terrain.m_Material->UploadSplatmapRegion(0, 0, 0, resolution, resolution);
    };
    RunInFrame([&]
               { prepare(upper, 65, false, 2); prepare(lower, 129, true, 6); });
    auto& upperTile = upper.GetComponent<TerrainComponent>();
    auto& lowerTile = lower.GetComponent<TerrainComponent>();
    const auto beforeUpper = upperTile.m_TerrainData->GetHeightData();
    const auto beforeLower = lowerTile.m_TerrainData->GetHeightData();

    CommandHistory history;
    TerrainEditorPanel panel;
    history.BeforeUndoRedo = [&]
    { panel.SettleEdits(); };
    panel.SetContext(GetSceneRef());
    panel.SetCommandHistory(&history);
    panel.SetEditMode(TerrainEditMode::Sculpt);
    EXPECT_FALSE(panel.IsAcquiringStroke(false));
    EXPECT_TRUE(panel.IsAcquiringStroke(true));
    RunInFrame([&]
               {
                   panel.OnUpdate(1, upper, { 32, 4, 32 }, true);
                   EXPECT_FALSE(panel.IsAcquiringStroke(true));
                   panel.OnUpdate(1, lower, { 48, 2, 48 }, true);
                   panel.OnUpdate(1, {}, {}, true);
                   // Release while the cursor is outside the viewport.
                   panel.OnFrameTick(true, false); });
    ASSERT_TRUE(history.CanUndo());
    EXPECT_GT(CountChanged(beforeUpper, upperTile.m_TerrainData->GetHeightData()), 0u);
    EXPECT_EQ(CountChanged(beforeLower, lowerTile.m_TerrainData->GetHeightData()), 0u);
    RunInFrame([&]
               { history.Undo(); });
    EXPECT_FALSE(history.CanUndo());
    EXPECT_EQ(CountChanged(beforeUpper, upperTile.m_TerrainData->GetHeightData()), 0u);

    const auto beforeUpperPaint = upperTile.m_Material->GetSplatmapData(0);
    const auto beforeLowerPaint = lowerTile.m_Material->GetSplatmapData(0);
    panel.SetEditMode(TerrainEditMode::Paint);
    panel.OnUpdate(0, upper, { 32, 4, 32 }, false);
    ASSERT_EQ(panel.GetPaintMaterial(), upperTile.m_Material.Raw());
    EXPECT_EQ(panel.GetPaintMaterial()->GetLayerCount(), 2u);
    RunInFrame([&]
               {
                   panel.OnUpdate(1, lower, { 24, 2, 24 }, true);
                   panel.OnUpdate(1, upper, { 48, 4, 48 }, true);
                   ASSERT_EQ(panel.GetPaintMaterial(), lowerTile.m_Material.Raw());
                   EXPECT_EQ(panel.GetPaintMaterial()->GetLayerCount(), 6u);
                   panel.OnUpdate(0, {}, {}, false); });
    ASSERT_TRUE(history.CanUndo());
    EXPECT_TRUE(upperTile.m_Material->GetSplatmapData(0) == beforeUpperPaint);
    EXPECT_FALSE(lowerTile.m_Material->GetSplatmapData(0) == beforeLowerPaint);
    RunInFrame([&]
               { history.Undo(); });
    EXPECT_FALSE(history.CanUndo());
    EXPECT_TRUE(lowerTile.m_Material->GetSplatmapData(0) == beforeLowerPaint);

    // A stroke can still be held when the user or automation navigates
    // history. Publishing that new stroke invalidates the previous redo.
    ASSERT_TRUE(history.CanRedo());
    RunInFrame([&]
               {
                   panel.OnUpdate(1, lower, { 24, 2, 24 }, true);
                   EXPECT_FALSE(history.Redo());
                   EXPECT_TRUE(history.Undo()); });
    EXPECT_TRUE(lowerTile.m_Material->GetSplatmapData(0) == beforeLowerPaint);
    ASSERT_TRUE(history.CanRedo());
    EXPECT_FALSE(panel.IsAcquiringStroke(true));
    // Alt held over the viewport filters the press to false while the button
    // stays down. Releasing Alt must not start a stroke from the same press.
    RunInFrame([&]
               {
                   panel.OnFrameTick(true, true);
                   panel.OnUpdate(1, lower, { 24, 2, 24 }, false); });
    RunInFrame([&]
               {
                   panel.OnFrameTick(true, true);
                   panel.OnUpdate(1, lower, { 24, 2, 24 }, true); });
    EXPECT_TRUE(history.CanRedo()) << "a filtered release cleared the interruption and the held button painted";
    EXPECT_TRUE(lowerTile.m_Material->GetSplatmapData(0) == beforeLowerPaint);
    EXPECT_FALSE(panel.IsAcquiringStroke(true));
    RunInFrame([&]
               {
                   panel.OnFrameTick(true, true);
                   panel.OnUpdate(1, lower, { 24, 2, 24 }, true);
                   panel.OnFrameTick(true, false); });
    EXPECT_TRUE(history.CanRedo());
    EXPECT_TRUE(lowerTile.m_Material->GetSplatmapData(0) == beforeLowerPaint);
    EXPECT_TRUE(panel.IsAcquiringStroke(true));
    RunInFrame([&]
               {
                   panel.OnUpdate(1, lower, { 24, 2, 24 }, true);
                   panel.OnFrameTick(true, false); });
    EXPECT_FALSE(lowerTile.m_Material->GetSplatmapData(0) == beforeLowerPaint);
    RunInFrame([&]
               { EXPECT_TRUE(history.Undo()); });

    panel.SetEditMode(TerrainEditMode::Erosion);
    panel.SetContinuousErosion(true);
    RunInFrame([&]
               { panel.OnFrameTick(true, false); });
    RunInFrame([&]
               { ASSERT_TRUE(history.Undo()); });
    ASSERT_TRUE(history.CanRedo());
    RunInFrame([&]
               { panel.OnFrameTick(true, false); panel.SettleEdits(); });
    EXPECT_TRUE(history.CanRedo()) << "a settled erosion session restarted and replaced its redo entry";
}

TEST_F(ParentedTerrainBrush, PaintedAndSculptedTexelsMatchTheWorldSpacePreviewCircle)
{
    OLO_ENSURE_GPU_OR_SKIP();
    TerrainGPUBrush brush;
    ASSERT_TRUE(brush.IsReady());
    constexpr glm::vec2 size{ kWorldSizeX, kWorldSizeZ };
    // Local X and Z project non-orthogonally and terrain heights change world XZ.
    // This defeats independent per-axis radius adjustment as well as a metric
    // that ignores the height under a paint texel.
    const glm::mat4 carrier = glm::scale(glm::mat4(1), { 2, 1, 0.65f });
    const glm::mat4 model = glm::rotate(glm::rotate(carrier, 0.55f, { 0, 1, 0 }), 0.82f, { 1, 0, 0 });
    auto reference = MakeTerrain();
    const glm::vec3 hit{ 111.4f, kHeightScale * reference->GetHeightAt(111.4f / size.x, 76.8f / size.y), 76.8f };
    const auto projection = TerrainBrushProjection::FromTerrain(model, hit.y, kHeightScale, *reference);
    const glm::vec3 worldHit(model * glm::vec4(hit, 1));

    auto cpuSculpt = MakeTerrain(), gpuSculpt = MakeTerrain();
    auto cpuPaint = MakeMaterial(2), gpuPaint = MakeMaterial(2);
    TerrainBrushSettings sculpt;
    // No sample centre lies within 2 cm of this boundary, including the
    // splatmap's half-texel offsets and sampler interpolation precision.
    sculpt.Radius = 18.75f;
    sculpt.Falloff = 0;
    TerrainPaintSettings paint;
    paint.Radius = sculpt.Radius;
    paint.Falloff = 0;
    paint.Strength = 1;
    paint.TargetLayer = 1;
    TerrainBrush::Apply(*cpuSculpt, sculpt, hit, size.x, size.y, kHeightScale, 1, projection);
    TerrainPaintBrush::Apply(*cpuPaint, paint, hit, size.x, size.y, 1, projection);
    RunInFrame([&]
               {
                   brush.ApplySculpt(*gpuSculpt, sculpt, hit, size.x, size.y, kHeightScale, 1, 0, projection);
                   brush.ApplyPaint(*gpuPaint, paint, hit, size.x, size.y, 1, projection); });

    const auto& baseline = reference->GetHeightData();
    const auto& cpuHeights = cpuSculpt->GetHeightData();
    const auto& gpuHeights = gpuSculpt->GetHeightData();
    const auto& cpuWeights = cpuPaint->GetSplatmapData(0);
    const auto& gpuWeights = gpuPaint->GetSplatmapData(0);
    u32 expectedSculpt = 0, expectedPaint = 0, wrongSculpt = 0, wrongPaint = 0;
    const auto insidePreview = [&](glm::vec2 uv, f32 h)
    {
        const glm::vec3 world(model * glm::vec4(uv.x * size.x, h * kHeightScale, uv.y * size.y, 1));
        return std::hypot(world.x - worldHit.x, world.z - worldHit.z) < sculpt.Radius;
    };
    for (u32 z = 0; z < kResolution; ++z)
    {
        for (u32 x = 0; x < kResolution; ++x)
        {
            const auto index = z * kResolution + x;
            const glm::vec2 sample = glm::vec2(x, z) / static_cast<f32>(kResolution - 1);
            const glm::vec2 texel = (glm::vec2(x, z) + 0.5f) / static_cast<f32>(kResolution);
            const bool sculpts = insidePreview(sample, baseline[index]);
            const bool paints = insidePreview(texel, reference->GetHeightAt(texel.x, texel.y));
            expectedSculpt += sculpts;
            expectedPaint += paints;
            wrongSculpt += (cpuHeights[index] > baseline[index]) != sculpts || (gpuHeights[index] > baseline[index]) != sculpts;
            wrongPaint += (cpuWeights[index * 4 + 1] > 0) != paints || (gpuWeights[index * 4 + 1] > 0) != paints;
        }
    }
    EXPECT_GT(expectedSculpt, 100u);
    EXPECT_GT(expectedPaint, 100u);
    EXPECT_EQ(wrongSculpt, 0u);
    EXPECT_EQ(wrongPaint, 0u);
    std::cout << "[ParentedTerrainBrush] " << expectedSculpt << " height samples and " << expectedPaint
              << " painted texels inside the world circle; wrong masks " << wrongSculpt << ", " << wrongPaint << '\n';
}

TEST_P(TerrainGPUBrushParity, MatchesTheCpuBrushOnANonSquareTerrain)
{
    OLO_ENSURE_GPU_OR_SKIP();

    TerrainGPUBrush gpuBrush;
    if (!gpuBrush.IsSculptReady())
    {
        GTEST_SKIP() << "Terrain_SculptBrush.comp did not compile in this environment";
    }

    TerrainBrushSettings settings;
    settings.Tool = GetParam();
    settings.Radius = 37.0f;
    settings.Strength = 0.8f;
    settings.Falloff = 0.6f;

    // Off-centre and off-grid: a centre that lands exactly on a texel hides an
    // off-by-half-texel sampling-convention error, which is the other classic
    // CPU/GPU disagreement in this area.
    const glm::vec3 worldPos{ 101.3f, 0.0f, 63.7f };
    constexpr f32 kDeltaTime = 1.0f / 60.0f;

    // --- CPU reference -------------------------------------------------------
    Ref<TerrainData> cpuTerrain = MakeTerrain();
    const TArray<f32> original = cpuTerrain->GetHeightData();
    const f32 targetHeight = cpuTerrain->GetHeightAt(worldPos.x / kWorldSizeX, worldPos.z / kWorldSizeZ);

    const TerrainBrush::DirtyRegion cpuRegion =
        TerrainBrush::Apply(*cpuTerrain, settings, worldPos, kWorldSizeX, kWorldSizeZ, kHeightScale, kDeltaTime);
    const TArray<f32> cpuResult = cpuTerrain->GetHeightData();

    ASSERT_GT(cpuRegion.Width, 0u) << "The CPU reference brush touched nothing — the test inputs are wrong, "
                                      "not the GPU kernel";
    const u32 cpuChanged = CountChanged(original, cpuResult);
    ASSERT_GT(cpuChanged, 100u) << "The CPU reference barely moved the field; parity against it would be "
                                   "vacuous";

    // --- GPU under test ------------------------------------------------------
    Ref<TerrainData> gpuTerrain = MakeTerrain();
    const TerrainBrush::DirtyRegion gpuRegion =
        gpuBrush.ApplySculpt(*gpuTerrain, settings, worldPos, kWorldSizeX, kWorldSizeZ, kHeightScale,
                             kDeltaTime, targetHeight);

    // Same rect: both go through TerrainBrushUtils::ComputeBrushRect, and this is
    // what pins that they really do.
    EXPECT_EQ(gpuRegion.X, cpuRegion.X);
    EXPECT_EQ(gpuRegion.Y, cpuRegion.Y);
    EXPECT_EQ(gpuRegion.Width, cpuRegion.Width);
    EXPECT_EQ(gpuRegion.Height, cpuRegion.Height);

    // The dispatch marks the mirror stale; reading it is what performs the single
    // sync, and asserting the flag first proves the brush did not read back itself.
    EXPECT_TRUE(gpuTerrain->IsCPUMirrorStale())
        << "ApplySculpt left the CPU mirror marked fresh — either it read the heightmap back (the cost "
           "this issue removes) or it forgot to call MarkGPUModified (so every CPU consumer now reads a "
           "pre-stroke surface, silently)";

    const TArray<f32> gpuResult = gpuTerrain->GetHeightData();
    EXPECT_FALSE(gpuTerrain->IsCPUMirrorStale()) << "Reading the mirror did not clear the stale flag";

    ASSERT_EQ(gpuResult.Num(), cpuResult.Num());
    EXPECT_GT(CountChanged(original, gpuResult), 100u) << "The GPU kernel dispatched but changed nothing";

    // Tolerance: both sides run the identical float formula, but the GPU evaluates
    // cos() and the divides at its own precision, and the R32F round-trip through
    // the texture costs nothing extra (it is the same 32-bit type). 1e-4 of the
    // normalized [0,1] height range is ~6 mm at this height scale — far below any
    // visible or physical difference, and far below what a space mismatch produces
    // (a wrong-radius brush differs by whole tenths at the rim).
    const FieldDiff diff = CompareFields(cpuResult, gpuResult);
    EXPECT_LT(diff.MaxAbs, 1e-4f)
        << "GPU brush diverged from the CPU brush by " << diff.MaxAbs << " at texel index " << diff.Index
        << " (x=" << (diff.Index % kResolution) << ", z=" << (diff.Index / kResolution) << ")";
}

INSTANTIATE_TEST_SUITE_P(AllTools, TerrainGPUBrushParity,
                         ::testing::Values(TerrainBrushTool::Raise,
                                           TerrainBrushTool::Lower,
                                           TerrainBrushTool::Smooth,
                                           TerrainBrushTool::Flatten,
                                           TerrainBrushTool::Level),
                         [](const ::testing::TestParamInfo<TerrainBrushTool>& info) -> std::string
                         {
                             switch (info.param)
                             {
                                 case TerrainBrushTool::Raise:
                                     return "Raise";
                                 case TerrainBrushTool::Lower:
                                     return "Lower";
                                 case TerrainBrushTool::Smooth:
                                     return "Smooth";
                                 case TerrainBrushTool::Flatten:
                                     return "Flatten";
                                 case TerrainBrushTool::Level:
                                     return "Level";
                             }
                             return "Unknown";
                         });

// The whole point of the move: the brush's CPU-side cost must not grow with the
// radius. This asserts the SHAPE of the cost, not a wall-clock number — a timing
// threshold on a shared dev box is a flake, and the per-texel work is now the
// GPU's, so what is being defended is that no CPU loop over the rect came back.
TEST(TerrainGPUBrush, DispatchCostDoesNotScaleWithBrushArea)
{
    OLO_ENSURE_GPU_OR_SKIP();

    TerrainGPUBrush gpuBrush;
    if (!gpuBrush.IsSculptReady())
    {
        GTEST_SKIP() << "Terrain_SculptBrush.comp did not compile in this environment";
    }

    Ref<TerrainData> terrain = MakeTerrain();
    const glm::vec3 worldPos{ kWorldSizeX * 0.5f, 0.0f, kWorldSizeZ * 0.5f };

    TerrainBrushSettings small;
    small.Tool = TerrainBrushTool::Raise;
    small.Radius = 4.0f;

    TerrainBrushSettings large = small;
    large.Radius = 120.0f;

    const auto smallRegion = gpuBrush.ApplySculpt(*terrain, small, worldPos, kWorldSizeX, kWorldSizeZ,
                                                  kHeightScale, 1.0f / 60.0f, 0.0f);
    const auto largeRegion = gpuBrush.ApplySculpt(*terrain, large, worldPos, kWorldSizeX, kWorldSizeZ,
                                                  kHeightScale, 1.0f / 60.0f, 0.0f);

    // Asserted here, before the timing below: the drained measurement reads the
    // mirror deliberately (that is how it forces the GPU to finish), which clears
    // this flag. Checking it afterwards tests the measurement harness, not the
    // brush — which is exactly what it did on the first run of this file.
    EXPECT_TRUE(terrain->IsCPUMirrorStale())
        << "A brush dispatch synced the CPU mirror — that is a full-map GPU->CPU transfer per stroke frame";

    // The rects differ by a large factor — so if any CPU work were proportional to
    // the rect, these two calls would not be comparable.
    const u64 smallArea = static_cast<u64>(smallRegion.Width) * smallRegion.Height;
    const u64 largeArea = static_cast<u64>(largeRegion.Width) * largeRegion.Height;
    ASSERT_GT(smallArea, 0u);
    ASSERT_GT(largeArea, smallArea * 50) << "The two radii did not produce meaningfully different areas; "
                                            "this test would not discriminate";

    // ---- reported measurement (not asserted) --------------------------------
    // The acceptance criterion is "stroke frame time is flat with respect to
    // brush radius". What a stroke frame actually costs the MAIN THREAD is what
    // is timed here — the GPU does the per-texel work asynchronously, so a
    // GPU-side timer would answer a different question than the one the issue
    // asks. The CPU brush is timed on the same radii as the baseline.
    constexpr u32 kIterations = 200;
    const auto timeCalls = [&](auto&& fn)
    {
        // One untimed call so shader binding / scratch allocation is not charged
        // to the first sample.
        fn();
        const auto start = std::chrono::steady_clock::now();
        for (u32 i = 0; i < kIterations; ++i)
            fn();
        const auto elapsed = std::chrono::steady_clock::now() - start;
        return std::chrono::duration<double, std::micro>(elapsed).count() / kIterations;
    };

    const double gpuSmallUs = timeCalls([&]
                                        { gpuBrush.ApplySculpt(*terrain, small, worldPos, kWorldSizeX, kWorldSizeZ, kHeightScale, 0.0f, 0.0f); });
    const double gpuLargeUs = timeCalls([&]
                                        { gpuBrush.ApplySculpt(*terrain, large, worldPos, kWorldSizeX, kWorldSizeZ, kHeightScale, 0.0f, 0.0f); });

    // A dispatch RETURNS before the GPU has run it, so the figures above are the
    // main-thread cost and nothing else. That is the number the "flat frame time"
    // criterion is about — but on its own it cannot distinguish a cheap dispatch
    // from a cheap dispatch that queues expensive work. So measure again with the
    // pipeline drained: submit the batch, then force completion by reading the
    // heightmap back, and charge the whole thing to the batch.
    const auto timeDrained = [&](const TerrainBrushSettings& settings)
    {
        gpuBrush.ApplySculpt(*terrain, settings, worldPos, kWorldSizeX, kWorldSizeZ, kHeightScale, 0.0f, 0.0f);
        (void)terrain->GetHeightData(); // warm-up drain, untimed
        const auto start = std::chrono::steady_clock::now();
        for (u32 i = 0; i < kIterations; ++i)
            gpuBrush.ApplySculpt(*terrain, settings, worldPos, kWorldSizeX, kWorldSizeZ, kHeightScale, 0.0f,
                                 0.0f);
        (void)terrain->GetHeightData(); // drains every queued dispatch
        const auto elapsed = std::chrono::steady_clock::now() - start;
        return std::chrono::duration<double, std::micro>(elapsed).count() / kIterations;
    };

    const double gpuSmallDrainedUs = timeDrained(small);
    const double gpuLargeDrainedUs = timeDrained(large);

    Ref<TerrainData> cpuTerrain = MakeTerrain();
    const double cpuSmallUs = timeCalls([&]
                                        { TerrainBrush::Apply(*cpuTerrain, small, worldPos, kWorldSizeX, kWorldSizeZ, kHeightScale, 0.0f); });
    const double cpuLargeUs = timeCalls([&]
                                        { TerrainBrush::Apply(*cpuTerrain, large, worldPos, kWorldSizeX, kWorldSizeZ, kHeightScale, 0.0f); });

    std::cout << "\n[ MEASURED ] main-thread cost per stroke frame, " << kIterations
              << " calls averaged, terrain " << kResolution << "^2\n"
              << "             brush rect r=" << small.Radius << ": " << smallRegion.Width << "x"
              << smallRegion.Height << " texels (" << smallArea << ")\n"
              << "             brush rect r=" << large.Radius << ": " << largeRegion.Width << "x"
              << largeRegion.Height << " texels (" << largeArea << ")\n"
              << "             area ratio large/small: "
              << (static_cast<double>(largeArea) / static_cast<double>(smallArea)) << "x\n"
              << "           main-thread only (dispatch returns before the GPU runs it):\n"
              << "             GPU  r=" << small.Radius << ": " << gpuSmallUs << " us\n"
              << "             GPU  r=" << large.Radius << ": " << gpuLargeUs << " us   (ratio "
              << (gpuLargeUs / gpuSmallUs) << "x)\n"
              << "           GPU work included (batch drained by a readback, cost per call):\n"
              << "             GPU  r=" << small.Radius << ": " << gpuSmallDrainedUs << " us\n"
              << "             GPU  r=" << large.Radius << ": " << gpuLargeDrainedUs << " us   (ratio "
              << (gpuLargeDrainedUs / gpuSmallDrainedUs) << "x)\n"
              << "           CPU brush baseline (all work is main-thread):\n"
              << "             CPU  r=" << small.Radius << ": " << cpuSmallUs << " us\n"
              << "             CPU  r=" << large.Radius << ": " << cpuLargeUs << " us   (ratio "
              << (cpuLargeUs / cpuSmallUs) << "x)\n";
}

// What removing the erosion readback actually bought, in microseconds. The old
// TerrainErosion::Apply did a full-heightmap GetData after EVERY iteration; that
// call still exists, once, as TerrainData::SyncFromGPU. Timing the two separately
// says how much of an iteration was dispatch and how much was the stall — which is
// the difference between erosion you can watch converge and erosion you wait for.
//
// Reported, not asserted: see the comment in DispatchCostDoesNotScaleWithBrushArea.
TEST(TerrainErosionInteractivity, ReportsDispatchCostAgainstTheRemovedReadback)
{
    OLO_ENSURE_GPU_OR_SKIP();

    TerrainErosion erosion;
    if (!erosion.IsReady())
    {
        GTEST_SKIP() << "Terrain_Erosion.comp did not compile in this environment";
    }

    Ref<TerrainData> terrain = MakeTerrain();

    ErosionSettings settings;
    settings.DropletCount = 70000; // the panel default

    constexpr u32 kIterations = 20;

    // Both shapes are timed end to end, with the pipeline drained inside the timed
    // region, because a dispatch RETURNS before the GPU has run it. Timing the
    // dispatch alone and calling the difference "the readback" would credit this
    // change with the entire cost of the erosion work itself — the first version of
    // this measurement did exactly that and reported a 573 ms "readback" for a
    // 66 KB texture, which is the GPU draining 20 queued iterations, not a transfer.

    // OLD shape: every iteration read the whole heightmap back before the next one.
    erosion.Apply(*terrain, settings);
    (void)terrain->GetHeightData(); // warm-up, untimed
    const auto oldStart = std::chrono::steady_clock::now();
    for (u32 i = 0; i < kIterations; ++i)
    {
        erosion.Apply(*terrain, settings);
        (void)terrain->GetHeightData(); // what TerrainErosion::Apply used to do inline
    }
    const double oldTotalMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - oldStart).count();

    // NEW shape: N dispatches, then ONE sync when a CPU consumer next asks.
    const auto newStart = std::chrono::steady_clock::now();
    for (u32 i = 0; i < kIterations; ++i)
        erosion.Apply(*terrain, settings);

    // N iterations leave exactly one pending sync, however many ran.
    ASSERT_TRUE(terrain->IsCPUMirrorStale());
    (void)terrain->GetHeightData();
    const double newTotalMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - newStart).count();

    EXPECT_FALSE(terrain->IsCPUMirrorStale());

    // What the editor's continuous-erosion mode actually pays per frame: it
    // dispatches and returns, and the GPU erodes while the frame carries on. This
    // is the figure the "interactive" criterion is about — the drained numbers
    // above are a throughput comparison, and deliberately stall in a way the
    // editor never does.
    erosion.Apply(*terrain, settings); // warm-up, untimed
    const auto mainThreadStart = std::chrono::steady_clock::now();
    for (u32 i = 0; i < kIterations; ++i)
        erosion.Apply(*terrain, settings);
    const double mainThreadUs =
        std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - mainThreadStart).count() /
        kIterations;
    (void)terrain->GetHeightData(); // drain, so the next test does not inherit the queue

    std::cout << "\n[ MEASURED ] erosion, terrain " << kResolution << "^2, "
              << settings.DropletCount << " droplets/iteration, " << kIterations << " iterations\n"
              << "           throughput, GPU drained inside the timed region:\n"
              << "             before (sync every iteration): " << oldTotalMs << " ms total, "
              << (oldTotalMs / kIterations) << " ms/iteration\n"
              << "             after  (one sync at the end):  " << newTotalMs << " ms total, "
              << (newTotalMs / kIterations) << " ms/iteration\n"
              << "             speedup: " << (oldTotalMs / newTotalMs) << "x\n"
              << "           main-thread cost per continuous-erosion frame (what the editor pays):\n"
              << "             " << mainThreadUs << " us/iteration — the GPU work overlaps the frame\n"
              << "           NOTE " << (newTotalMs / kIterations) << " ms of GPU work per iteration at "
              << settings.DropletCount << " droplets is the erosion itself, not the readback;\n"
              << "                the droplet count is what sets how fast it converges per frame.\n";
}

// -----------------------------------------------------------------------------
// Paint parity
// -----------------------------------------------------------------------------

TEST(TerrainGPUPaintBrush, MatchesTheCpuPaintBrushAcrossBothSplatmaps)
{
    OLO_ENSURE_GPU_OR_SKIP();

    TerrainGPUBrush gpuBrush;
    if (!gpuBrush.IsPaintReady())
    {
        GTEST_SKIP() << "Terrain_PaintBrush.comp did not compile in this environment";
    }

    // Six layers, so the second splatmap participates in the re-normalisation —
    // the case where painting one layer must rewrite the OTHER texture too.
    constexpr u32 kLayerCount = 6;
    TerrainPaintSettings settings;
    settings.TargetLayer = 4; // lives in splatmap 1
    settings.Radius = 29.0f;
    settings.Strength = 0.9f;
    settings.Falloff = 0.4f;

    const glm::vec3 worldPos{ 88.5f, 0.0f, 71.25f };
    constexpr f32 kDeltaTime = 1.0f / 60.0f;

    Ref<TerrainMaterial> cpuMaterial = MakeMaterial(kLayerCount);
    const TerrainPaintBrush::DirtyRegion cpuRegion =
        TerrainPaintBrush::Apply(*cpuMaterial, settings, worldPos, kWorldSizeX, kWorldSizeZ, kDeltaTime);
    ASSERT_GT(cpuRegion.Width, 0u);
    const TArray<u8> cpuSplat0 = cpuMaterial->GetSplatmapData(0);
    const TArray<u8> cpuSplat1 = cpuMaterial->GetSplatmapData(1);

    Ref<TerrainMaterial> gpuMaterial = MakeMaterial(kLayerCount);
    const TerrainPaintBrush::DirtyRegion gpuRegion =
        gpuBrush.ApplyPaint(*gpuMaterial, settings, worldPos, kWorldSizeX, kWorldSizeZ, kDeltaTime);

    EXPECT_EQ(gpuRegion.X, cpuRegion.X);
    EXPECT_EQ(gpuRegion.Y, cpuRegion.Y);
    EXPECT_EQ(gpuRegion.Width, cpuRegion.Width);
    EXPECT_EQ(gpuRegion.Height, cpuRegion.Height);

    EXPECT_TRUE(gpuMaterial->AreCPUSplatmapsStale())
        << "ApplyPaint did not mark the splatmap mirror stale — every CPU consumer (foliage density masks, "
           "save) would keep reading the pre-stroke splatmap";

    const TArray<u8> gpuSplat0 = gpuMaterial->GetSplatmapData(0);
    const TArray<u8> gpuSplat1 = gpuMaterial->GetSplatmapData(1);
    // All four, not just the two pairs: the loop below is bounded by
    // cpuSplat0.Num() and indexes cpuSplat1/gpuSplat1 with the same i, so pairing
    // the sizes up separately would still let a short splatmap 1 read out of bounds.
    ASSERT_EQ(gpuSplat0.Num(), cpuSplat0.Num());
    ASSERT_EQ(gpuSplat1.Num(), cpuSplat1.Num());
    ASSERT_EQ(cpuSplat1.Num(), cpuSplat0.Num());

    // Tolerance of one level, not zero: both sides quantise to u8 at every
    // assignment, and the GPU reaches those bytes through an RGBA8 unorm image
    // whose float round-trip can land either side of a .5 boundary the CPU's
    // truncation resolves the other way. A real divergence — a wrong channel, a
    // missing normalisation, a mis-scaled radius — moves whole tens of levels.
    i32 worst0 = 0;
    i32 worst1 = 0;
    sizet worstIndex = 0;
    for (sizet i = 0; i < cpuSplat0.Num(); ++i)
    {
        const i32 d0 = std::abs(static_cast<i32>(cpuSplat0[i]) - static_cast<i32>(gpuSplat0[i]));
        const i32 d1 = std::abs(static_cast<i32>(cpuSplat1[i]) - static_cast<i32>(gpuSplat1[i]));
        if (d0 > worst0)
        {
            worst0 = d0;
            worstIndex = i;
        }
        worst1 = std::max(worst1, d1);
    }

    EXPECT_LE(worst0, 1) << "Splatmap 0 diverged by " << worst0 << " levels at byte " << worstIndex
                         << " — splatmap 0 is not the painted one, so this is the re-normalisation "
                            "disagreeing, not the deposit";
    EXPECT_LE(worst1, 1) << "Splatmap 1 (the painted one) diverged by " << worst1 << " levels";

    // Guard against a vacuous pass: the stroke must actually have painted.
    const u32 layerChannel = settings.TargetLayer % 4;
    u32 painted = 0;
    for (sizet px = layerChannel; px < gpuSplat1.Num(); px += 4)
    {
        if (gpuSplat1[px] > 0)
            ++painted;
    }
    EXPECT_GT(painted, 100u) << "The GPU paint kernel dispatched but deposited nothing";
}

// -----------------------------------------------------------------------------
// The sync point
// -----------------------------------------------------------------------------

TEST(TerrainDataSyncPoint, GpuEditsReachEveryCpuConsumerThroughOneSync)
{
    OLO_ENSURE_GPU_OR_SKIP();

    TerrainGPUBrush gpuBrush;
    if (!gpuBrush.IsSculptReady())
    {
        GTEST_SKIP() << "Terrain_SculptBrush.comp did not compile in this environment";
    }

    Ref<TerrainData> terrain = MakeTerrain();
    const TArray<f32> before = terrain->GetHeightData();
    EXPECT_FALSE(terrain->IsCPUMirrorStale());

    TerrainBrushSettings settings;
    settings.Tool = TerrainBrushTool::Raise;
    settings.Radius = 40.0f;
    settings.Strength = 1.0f;

    const glm::vec3 worldPos{ kWorldSizeX * 0.5f, 0.0f, kWorldSizeZ * 0.5f };
    const auto region = gpuBrush.ApplySculpt(*terrain, settings, worldPos, kWorldSizeX, kWorldSizeZ,
                                             kHeightScale, 1.0f / 30.0f, 0.0f);
    ASSERT_GT(region.Width, 0u);

    // GetHeightAt is the query the physics height field and gameplay both reach
    // through. It must see the GPU edit — this is the assertion that separates
    // "the terrain looks right" from "gameplay agrees with it".
    const f32 sampled = terrain->GetHeightAt(0.5f, 0.5f);
    const sizet centreIndex = static_cast<sizet>(kResolution / 2) * kResolution + (kResolution / 2);
    EXPECT_GT(sampled, before[centreIndex])
        << "GetHeightAt returned the PRE-stroke height after a GPU sculpt. The CPU mirror is stale and "
           "nothing synced it — the physics height field, height queries and save would all silently "
           "disagree with what is on screen.";

    // And the raw mirror agrees with the query.
    const TArray<f32> after = terrain->GetHeightData();
    EXPECT_GT(after[centreIndex], before[centreIndex]);
    EXPECT_GT(CountChanged(before, after), 100u);
}

TEST(TerrainDataSyncPoint, UploadingTheMirrorDischargesThePendingSync)
{
    OLO_ENSURE_GPU_OR_SKIP();

    Ref<TerrainData> terrain = MakeTerrain();
    terrain->MarkGPUModified();
    ASSERT_TRUE(terrain->IsCPUMirrorStale());

    // A CPU-side write pushed to the GPU makes the two agree again. If the flag
    // survived, the very next read would pull the freshly uploaded data back —
    // harmless but pointless — and if the flag were checked BEFORE the upload the
    // read would clobber the write. Both orderings look fine in a screenshot.
    terrain->UploadToGPU();
    EXPECT_FALSE(terrain->IsCPUMirrorStale());
}

// Weights that were derived from edited heights do not fit the ground Play builds
// from its source, so every writer has to say where it wrote (#2193).
TEST(TerrainDataSyncPoint, EveryHeightWriterRecordsWhereItWrote)
{
    OLO_ENSURE_GPU_OR_SKIP();

    TerrainBrushSettings settings;
    settings.Tool = TerrainBrushTool::Raise;
    settings.Radius = 20.0f;
    settings.Strength = 1.0f;
    const glm::vec3 centre{ kWorldSizeX * 0.5f, 0.0f, kWorldSizeZ * 0.5f };
    const auto corners = [](const TerrainBrush::DirtyRegion& dirty)
    { return glm::uvec4(dirty.X, dirty.Y, dirty.X + dirty.Width, dirty.Y + dirty.Height); };

    {
        SCOPED_TRACE("CPU brush and its undo");
        Ref<TerrainData> terrain = MakeTerrain();
        EXPECT_FALSE(terrain->GetReplacedRegion());
        const auto dirty = TerrainBrush::Apply(*terrain, settings, centre, kWorldSizeX, kWorldSizeZ, kHeightScale, 1.0f / 30.0f);
        ASSERT_GT(dirty.Width, 0u);
        terrain->UploadRegionToGPU(dirty.X, dirty.Y, dirty.Width, dirty.Height);
        EXPECT_TRUE(terrain->GetReplacedRegion() == corners(dirty));

        Ref<TerrainData> undone = MakeTerrain();
        TArray<f32> old;
        old.Init(0.5f, 4);
        TerrainSculptCommand command(undone, nullptr, kWorldSizeX, kWorldSizeZ, kHeightScale, 6, 9, 2, 2, old, old);
        command.Undo();
        EXPECT_TRUE(undone->GetReplacedRegion() == glm::uvec4(6, 9, 8, 11));
    }

    TerrainGPUBrush gpuBrush;
    if (!gpuBrush.IsSculptReady())
    {
        GTEST_SKIP() << "Terrain_SculptBrush.comp did not compile in this environment";
    }
    {
        SCOPED_TRACE("GPU brush and its undo");
        Ref<TerrainData> terrain = MakeTerrain();
        const auto dirty = gpuBrush.ApplySculpt(*terrain, settings, centre, kWorldSizeX, kWorldSizeZ, kHeightScale, 1.0f / 30.0f, 0.0f);
        ASSERT_GT(dirty.Width, 0u);
        EXPECT_TRUE(terrain->GetReplacedRegion() == corners(dirty));

        Ref<TerrainData> undone = MakeTerrain();
        auto stack = Ref<TerrainTextureUndoStack>::Create();
        const auto before = stack->Capture(undone->GetGPUHeightmap(), 6, 9, 2, 2);
        const auto after = stack->Capture(undone->GetGPUHeightmap(), 6, 9, 2, 2);
        TerrainGPUSculptCommand command(undone, nullptr, stack, kWorldSizeX, kWorldSizeZ, kHeightScale, 6, 9, 2, 2, before, after);
        command.Undo();
        EXPECT_TRUE(undone->GetReplacedRegion() == glm::uvec4(6, 9, 8, 11));
    }

    TerrainErosion erosion;
    if (!erosion.IsReady())
    {
        GTEST_SKIP() << "the erosion shader did not compile in this environment";
    }
    Ref<TerrainData> terrain = MakeTerrain();
    ErosionSettings droplets;
    droplets.DropletCount = 256;
    erosion.Apply(*terrain, droplets);
    EXPECT_TRUE(terrain->GetReplacedRegion() == glm::uvec4(0, 0, kResolution, kResolution));
}

// -----------------------------------------------------------------------------
// The undo ring
// -----------------------------------------------------------------------------

TEST(TerrainTextureUndoStack, SnapshotAndRestoreRoundTripARegion)
{
    OLO_ENSURE_GPU_OR_SKIP();

    TerrainGPUBrush gpuBrush;
    if (!gpuBrush.IsSculptReady())
    {
        GTEST_SKIP() << "Terrain_SculptBrush.comp did not compile in this environment";
    }

    Ref<TerrainData> terrain = MakeTerrain();
    const TArray<f32> original = terrain->GetHeightData();

    TerrainTextureUndoStack stack;
    const auto snapshot = stack.Capture(terrain->GetGPUHeightmap(), 0, 0, kResolution, kResolution);
    ASSERT_NE(snapshot, TerrainTextureUndoStack::kInvalidSnapshot);

    TerrainBrushSettings settings;
    settings.Tool = TerrainBrushTool::Raise;
    settings.Radius = 45.0f;
    settings.Strength = 1.0f;
    const glm::vec3 worldPos{ kWorldSizeX * 0.5f, 0.0f, kWorldSizeZ * 0.5f };
    ASSERT_GT(gpuBrush.ApplySculpt(*terrain, settings, worldPos, kWorldSizeX, kWorldSizeZ, kHeightScale,
                                   1.0f / 30.0f, 0.0f)
                  .Width,
              0u);

    const TArray<f32> edited = terrain->GetHeightData();
    ASSERT_GT(CountChanged(original, edited), 100u) << "The stroke changed nothing; the restore below "
                                                       "would pass trivially";

    ASSERT_TRUE(stack.Restore(snapshot, terrain->GetGPUHeightmap()));
    terrain->MarkGPUModified();

    const TArray<f32> restored = terrain->GetHeightData();
    const FieldDiff diff = CompareFields(original, restored);
    EXPECT_LE(diff.MaxAbs, 0.0f) << "Undo did not restore the pre-stroke field exactly (worst diff "
                                 << diff.MaxAbs << " at index " << diff.Index
                                 << "). A blit-based undo is a byte copy — any difference at all means the "
                                    "rect or the offsets are wrong, not that precision was lost.";
}

TEST(TerrainTextureUndoStack, EvictsOldestOnceOverBudgetAndRefusesTheEvictedStep)
{
    OLO_ENSURE_GPU_OR_SKIP();

    Ref<TerrainData> terrain = MakeTerrain();
    Ref<Texture2D> heightmap = terrain->GetGPUHeightmap();
    ASSERT_TRUE(heightmap);

    // Room for three entries and no more. The entry cap and the byte cap are
    // separate bounds; this exercises the entry one, which is the bound a session
    // of many small dabs hits first.
    TerrainTextureUndoStack stack(3, 64ull * 1024 * 1024);

    std::vector<TerrainTextureUndoStack::SnapshotId> ids;
    for (u32 i = 0; i < 5; ++i)
    {
        const auto id = stack.Capture(heightmap, 0, 0, 16, 16);
        ASSERT_NE(id, TerrainTextureUndoStack::kInvalidSnapshot);
        ids.push_back(id);
    }

    EXPECT_EQ(stack.GetEntryCount(), 3u);
    EXPECT_EQ(stack.GetEvictionCount(), 2u)
        << "Entries were dropped without being counted, or were not dropped at all — a ring that never "
           "evicts is a VRAM leak that only shows up after a long editing session";

    // The two oldest are gone and must REPORT that, not silently restore something.
    EXPECT_FALSE(stack.Contains(ids[0]));
    EXPECT_FALSE(stack.Contains(ids[1]));
    EXPECT_FALSE(stack.Restore(ids[0], heightmap));
    EXPECT_TRUE(stack.Contains(ids[4]));
    EXPECT_TRUE(stack.Restore(ids[4], heightmap));

    // Releasing gives the budget back, so a discarded redo branch does not
    // permanently shrink the usable history.
    const sizet bytesBefore = stack.GetBytesUsed();
    ASSERT_GT(bytesBefore, 0u);
    stack.Release(ids[4]);
    EXPECT_LT(stack.GetBytesUsed(), bytesBefore);
    EXPECT_EQ(stack.GetEntryCount(), 2u);
}

TEST(TerrainTextureUndoStack, ByteBudgetBoundsASingleOversizedCapture)
{
    OLO_ENSURE_GPU_OR_SKIP();

    Ref<TerrainData> terrain = MakeTerrain();
    Ref<Texture2D> heightmap = terrain->GetGPUHeightmap();
    ASSERT_TRUE(heightmap);

    // A budget smaller than one full-map snapshot. The newest entry is evicted
    // along with everything else rather than being allowed to sit outside the
    // budget — a "keep at least the latest" exemption is how a bounded cache
    // quietly becomes unbounded when every entry is oversized.
    const sizet oneSnapshot = static_cast<sizet>(kResolution) * kResolution * sizeof(f32);
    TerrainTextureUndoStack stack(64, oneSnapshot / 2);

    // Capture must REFUSE, not hand back an id it has already dropped: a caller
    // that got a plausible id would build an undo command whose first press
    // silently does nothing.
    const auto id = stack.Capture(heightmap, 0, 0, kResolution, kResolution);
    EXPECT_EQ(id, TerrainTextureUndoStack::kInvalidSnapshot)
        << "Capture returned an id for a snapshot that its own budget check evicted";

    EXPECT_LE(stack.GetBytesUsed(), stack.GetMaxBytes());
    EXPECT_FALSE(stack.Contains(id));
    EXPECT_FALSE(stack.Restore(id, heightmap))
        << "An over-budget snapshot stayed usable — the byte bound is not actually bounding anything";
}

TEST(TerrainTextureUndoStack, FullCopyReusesItsSlotAcrossStrokes)
{
    OLO_ENSURE_GPU_OR_SKIP();

    Ref<TerrainData> terrain = MakeTerrain();
    Ref<Texture2D> heightmap = terrain->GetGPUHeightmap();
    ASSERT_TRUE(heightmap);

    Ref<Texture2D> slot;
    ASSERT_TRUE(TerrainTextureUndoStack::EnsureFullCopy(slot, heightmap));
    ASSERT_TRUE(slot);
    EXPECT_EQ(slot->GetWidth(), kResolution);
    EXPECT_EQ(slot->GetHeight(), kResolution);

    // A second stroke must not allocate again — this copy happens on every mouse
    // press, so reallocating each time would be a full-map allocation per stroke.
    Texture2D* firstAddress = slot.Raw();
    ASSERT_TRUE(TerrainTextureUndoStack::EnsureFullCopy(slot, heightmap));
    EXPECT_EQ(slot.Raw(), firstAddress);

    // A terrain regenerated at a different resolution must force a new slot rather
    // than reusing one the copy cannot legally target.
    Ref<TerrainData> smaller = Ref<TerrainData>::Create();
    smaller->CreateFlat(64, 0.25f);
    ASSERT_TRUE(TerrainTextureUndoStack::EnsureFullCopy(slot, smaller->GetGPUHeightmap()));
    EXPECT_EQ(slot->GetWidth(), 64u);
}
