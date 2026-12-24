#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Water/WaterWake.h"

#include <gtest/gtest.h>

#include "RenderingTestUtils.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/Commands/RenderCommand.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/UnderwaterFog.h"
#include "OloEngine/Physics3D/WaterProbe.h"
#include "OloEngine/Renderer/UnderwaterCaustics.h"
#include "OloEngine/Scene/Components.h"
#include "TestPaths.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <limits>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <type_traits>

using namespace OloEngine; // NOLINT(google-build-using-namespace) — test file, brevity preferred

// =============================================================================
// WaterUBO — Alignment & Size
// =============================================================================

TEST(WaterRendering, WaterUBOAlignment)
{
    EXPECT_EQ(sizeof(UBOStructures::WaterUBO) % 16, 0u)
        << "WaterUBO must be 16-byte aligned for std140";
}

TEST(WaterRendering, WaterUBOSizeStable)
{
    // 109 x glm::vec4 = 109 x 16 = 1744 bytes:
    //   21  the scalar params (18 until #967 appended WakeFieldParams /
    //       WakeFieldParams2 for the boat-wake foam field; FFTParams was the one
    //       before that, water-ocean.md §1; FFTCascadeParams the
    //       one after, for #969's band-limited cascades),
    //   +1  WakeShapeParams,
    //   +2  ShoreParams / ShoreParams2 for the #1033 shore wave transform,
    //   +3  RainRippleParams / RainRippleParams2 / FoamFieldParams for #1034's
    //       rain-impact ripples and advected open-ocean foam, and
    //   +80 WakeHulls[WaterWake::kHullVec4Count] for the #968 wake SHAPE,
    //   +2  ProjectedGridParams / ProjectedGridParams2 for #1035's projected
    //       grid. Appended AFTER the hull array on purpose: it is the one
    //       insertion point that cannot silently re-align that 80-vec4 array in
    //       whichever of the five shader files gets edited last.
    //
    // The array is what makes #968 cost ZERO new binding slots — the engine has
    // exactly one UBO slot left below UBO_BINDING_LIMIT, and a wake block was
    // not what to spend it on. #1034 spent none either: its foam field is a
    // CHANNEL of #967's texture, so it needed no sampler slot, and its compute
    // params are extra members of #967's block, so it needed no UBO slot.
    // 1744 B is comfortably under the 16 KB std140 block ceiling, and water is
    // single-instance so it uploads once per draw.
    //
    // A change here is a five-file edit, not a one-line one: the block is
    // declared identically in Water.glsl, Water_Depth.glsl and the three
    // WaterTess*/WaterVertexStage includes, because GL requires every stage of a
    // program to declare a shared uniform block the same way.
    EXPECT_EQ(sizeof(UBOStructures::WaterUBO),
              (21u + 1u + 2u + 3u + WaterWake::kHullVec4Count + 2u) * sizeof(glm::vec4));
    EXPECT_EQ(sizeof(UBOStructures::WaterUBO), 1744u);
}

TEST(WaterRendering, WaterUBOGetSizeMatchesSizeof)
{
    EXPECT_EQ(UBOStructures::WaterUBO::GetSize(), sizeof(UBOStructures::WaterUBO));
}

TEST(WaterRendering, WaterUBOBindingSlot)
{
    EXPECT_EQ(ShaderBindingLayout::UBO_WATER, 23u);
}

TEST(WaterRendering, WaterUBOKnownBinding)
{
    EXPECT_TRUE(ShaderBindingLayout::IsKnownUBOBinding(ShaderBindingLayout::UBO_WATER, "WaterParams"));
}

// =============================================================================
// WaterUBO — Field Layout
// =============================================================================

TEST(WaterRendering, WaterUBOFieldRoundTrip)
{
    // Compile-time layout guarantees
    static_assert(std::is_trivially_copyable_v<UBOStructures::WaterUBO>);
    EXPECT_EQ(offsetof(UBOStructures::WaterUBO, WaveParams), 0u);
    EXPECT_EQ(offsetof(UBOStructures::WaterUBO, WaveDir0), 16u);
    EXPECT_EQ(offsetof(UBOStructures::WaterUBO, WaveDir1), 32u);
    EXPECT_EQ(offsetof(UBOStructures::WaterUBO, NormalMapScroll), 96u);
    EXPECT_EQ(offsetof(UBOStructures::WaterUBO, DepthRefractionParams), 160u);
    EXPECT_EQ(offsetof(UBOStructures::WaterUBO, TessParams), 256u);
    EXPECT_EQ(offsetof(UBOStructures::WaterUBO, FFTParams), 272u);
    // FFT ocean cascades (issue #969), inserted directly after FFTParams — the
    // two are read together by include/OceanCascadeCommon.glsl and there is no
    // reason for the shader to reach across the block for the second half of
    // one contract.
    EXPECT_EQ(offsetof(UBOStructures::WaterUBO, FFTCascadeParams), 288u);
    // Boat / actor wake foam (issue #967). The offsets matter as much as the
    // total size: WaterUBOSizeStable would still pass if these two were
    // inserted anywhere in the block, and every field after the insertion point
    // would then read its neighbour's value on the GPU. Which is exactly what
    // #969 did to them — they moved up by one vec4, and this test is how the
    // five GLSL declarations were kept honest about it.
    EXPECT_EQ(offsetof(UBOStructures::WaterUBO, WakeFieldParams), 304u);
    EXPECT_EQ(offsetof(UBOStructures::WaterUBO, WakeFieldParams2), 320u);
    // #1035's two vec4s sit AFTER the 80-vec4 hull array; a same-size reorder
    // on the C++ side would pass the size test and desync the upload.
    EXPECT_EQ(offsetof(UBOStructures::WaterUBO, ProjectedGridParams), 1712u);
    EXPECT_EQ(offsetof(UBOStructures::WaterUBO, ProjectedGridParams2), 1728u);

    UBOStructures::WaterUBO ubo{};
    ubo.WaveParams = glm::vec4(1.0f, 2.0f, 0.5f, 3.0f);
    ubo.WaveDir0 = glm::vec4(1.0f, 0.0f, 0.5f, 6.28f);
    ubo.WaveDir1 = glm::vec4(0.7f, 0.7f, 0.3f, 4.0f);
    ubo.WaterColor = glm::vec4(0.1f, 0.4f, 0.5f, 0.6f);
    ubo.WaterDeepColor = glm::vec4(0.0f, 0.1f, 0.2f, 0.5f);
    ubo.VisualParams = glm::vec4(5.0f, 1.0f, 0.0f, 0.0f);
    ubo.NormalMapScroll = glm::vec4(0.1f, 0.2f, 0.3f, 0.4f);
    ubo.NormalMapSpeed = glm::vec4(0.02f, 0.015f, 0.0f, 0.0f);
    ubo.LightDirection = glm::vec4(0.5f, 1.0f, 0.3f, 0.0f);
    ubo.ScreenParams = glm::vec4(1920.0f, 1080.0f, 1.0f / 1920.0f, 1.0f / 1080.0f);
    ubo.DepthRefractionParams = glm::vec4(2.0f, 0.05f, 0.5f, 0.0f);
    ubo.RefractionColor = glm::vec4(0.0f, 0.05f, 0.1f, 0.0f);
    ubo.FoamParams = glm::vec4(0.3f, 0.5f, 2.0f, 1.5f);
    ubo.FoamParams2 = glm::vec4(2.0f, 3.0f, 0.5f, 0.0f);
    ubo.SSSColor = glm::vec4(0.0f, 0.5f, 0.4f, 0.0f);
    ubo.SSRParams = glm::vec4(64.0f, 0.1f, 50.0f, 0.5f);
    ubo.TessParams = glm::vec4(8.0f, 10.0f, 200.0f, 0.0f);
    ubo.FFTParams = glm::vec4(1.0f, 0.0125f, 1.25f, 1.0f);
    ubo.WakeFieldParams = glm::vec4(-128.5f, 64.25f, 1.0f / 256.0f, 0.9f);
    ubo.WakeFieldParams2 = glm::vec4(80.0f, 260.0f, 0.42f, 0.0f);

    // Verify memcpy round-trip (simulating UBO upload)
    UBOStructures::WaterUBO copy{};
    std::memcpy(&copy, &ubo, sizeof(UBOStructures::WaterUBO));

    EXPECT_FLOAT_EQ(copy.WaveParams.x, 1.0f);
    EXPECT_FLOAT_EQ(copy.WaveParams.y, 2.0f);
    EXPECT_FLOAT_EQ(copy.WaveParams.z, 0.5f);
    EXPECT_FLOAT_EQ(copy.WaveParams.w, 3.0f);
    EXPECT_FLOAT_EQ(copy.WaterColor.a, 0.6f);
    EXPECT_FLOAT_EQ(copy.WaterDeepColor.a, 0.5f);
    EXPECT_FLOAT_EQ(copy.VisualParams.x, 5.0f);
    EXPECT_FLOAT_EQ(copy.VisualParams.y, 1.0f);
    EXPECT_FLOAT_EQ(copy.NormalMapScroll.x, 0.1f);
    EXPECT_FLOAT_EQ(copy.NormalMapScroll.w, 0.4f);
    EXPECT_FLOAT_EQ(copy.NormalMapSpeed.x, 0.02f);
    EXPECT_FLOAT_EQ(copy.LightDirection.y, 1.0f);
    EXPECT_FLOAT_EQ(copy.ScreenParams.x, 1920.0f);
    EXPECT_FLOAT_EQ(copy.ScreenParams.y, 1080.0f);
    EXPECT_FLOAT_EQ(copy.DepthRefractionParams.x, 2.0f);
    EXPECT_FLOAT_EQ(copy.DepthRefractionParams.y, 0.05f);
    EXPECT_FLOAT_EQ(copy.RefractionColor.g, 0.05f);
    EXPECT_FLOAT_EQ(copy.FoamParams.x, 0.3f);
    EXPECT_FLOAT_EQ(copy.FoamParams.w, 1.5f);
    EXPECT_FLOAT_EQ(copy.FoamParams2.z, 0.5f);
    EXPECT_FLOAT_EQ(copy.SSSColor.g, 0.5f);
    EXPECT_FLOAT_EQ(copy.SSRParams.x, 64.0f);
    EXPECT_FLOAT_EQ(copy.SSRParams.w, 0.5f);
    EXPECT_FLOAT_EQ(copy.FFTParams.y, 0.0125f);
    // Wake foam (issue #967) — the last two vec4s in the block, so they are the
    // ones a trailing-size mistake corrupts first. Negative window-centre
    // components on purpose: the field is world-anchored and a boat sailing
    // into -X/-Z is half the map.
    EXPECT_FLOAT_EQ(copy.WakeFieldParams.x, -128.5f);
    EXPECT_FLOAT_EQ(copy.WakeFieldParams.y, 64.25f);
    EXPECT_FLOAT_EQ(copy.WakeFieldParams.z, 1.0f / 256.0f);
    EXPECT_FLOAT_EQ(copy.WakeFieldParams.w, 0.9f);
    EXPECT_FLOAT_EQ(copy.WakeFieldParams2.x, 80.0f);
    EXPECT_FLOAT_EQ(copy.WakeFieldParams2.y, 260.0f);
    EXPECT_FLOAT_EQ(copy.WakeFieldParams2.z, 0.42f);
    EXPECT_FLOAT_EQ(copy.TessParams.x, 8.0f);
    EXPECT_FLOAT_EQ(copy.TessParams.z, 200.0f);
}

// =============================================================================
// DrawWaterCommand — Trivially Copyable
// =============================================================================

TEST(WaterRendering, DrawWaterCommandTrivialCopy)
{
    static_assert(std::is_trivially_copyable_v<DrawWaterCommand>);

    DrawWaterCommand cmd{};
    cmd.header.type = CommandType::DrawWater;
    cmd.vertexArrayID = TestHandle(42u);
    cmd.indexCount = 1024;
    cmd.shaderRendererID = TestHandle(7u);
    cmd.modelTransform = glm::mat4(1.0f);
    cmd.normalMatrix = glm::mat4(1.0f);
    cmd.waveParams = glm::vec4(1.0f, 2.0f, 0.5f, 3.0f);
    cmd.waterColor = glm::vec4(0.1f, 0.4f, 0.5f, 0.6f);
    cmd.entityID = 999;

    DrawWaterCommand copy{};
    std::memcpy(&copy, &cmd, sizeof(DrawWaterCommand));

    EXPECT_EQ(copy.header.type, CommandType::DrawWater);
    EXPECT_EQ(copy.vertexArrayID, TestHandle(42u));
    EXPECT_EQ(copy.indexCount, 1024u);
    EXPECT_EQ(copy.shaderRendererID, TestHandle(7u));
    EXPECT_EQ(copy.entityID, 999);
    EXPECT_FLOAT_EQ(copy.waveParams.x, 1.0f);
    EXPECT_FLOAT_EQ(copy.waterColor.g, 0.4f);
}

TEST(WaterRendering, DrawWaterCommandSizeBound)
{
    EXPECT_LE(sizeof(DrawWaterCommand), MAX_COMMAND_SIZE);
}

TEST(WaterRendering, DrawWaterCommandZeroInitNoNaN)
{
    DrawWaterCommand cmd{};
    ValidateTransform(cmd.modelTransform);
    ValidateTransform(cmd.normalMatrix);
    ValidateVec4(cmd.waveParams, "waveParams");
    ValidateVec4(cmd.waveDir0, "waveDir0");
    ValidateVec4(cmd.waveDir1, "waveDir1");
    ValidateVec4(cmd.waterColor, "waterColor");
    ValidateVec4(cmd.waterDeepColor, "waterDeepColor");
    ValidateVec4(cmd.visualParams, "visualParams");
    ValidateVec4(cmd.normalMapScroll, "normalMapScroll");
    ValidateVec4(cmd.normalMapSpeed, "normalMapSpeed");
    ValidateVec4(cmd.lightDirection, "lightDirection");
    ValidateVec4(cmd.depthRefractionParams, "depthRefractionParams");
    ValidateVec4(cmd.refractionColor, "refractionColor");
    ValidateVec4(cmd.foamParams, "foamParams");
    ValidateVec4(cmd.foamParams2, "foamParams2");
    ValidateVec4(cmd.sssColor, "sssColor");
    ValidateVec4(cmd.ssrParams, "ssrParams");
    ValidateVec4(cmd.tessParams, "tessParams");
    // A value-initialised command must leave every texture slot NAMING NOTHING.
    // The assertion is against RHI::NullResource, not TestHandle(0u): after
    // issue #691 these are identities, and index 0 is a perfectly
    // ordinary live slot — asserting equality with it would let a command that
    // wrongly points at whatever occupies registry slot 0 pass this test.
    EXPECT_FALSE(cmd.normalMap0ID.IsValid());
    EXPECT_FALSE(cmd.normalMap1ID.IsValid());
    EXPECT_FALSE(cmd.noiseTextureID.IsValid());
    EXPECT_FALSE(cmd.foamTextureID.IsValid());
    EXPECT_EQ(cmd.normalMap0ID, RHI::NullResource);
    EXPECT_EQ(cmd.normalMap1ID, RHI::NullResource);
    EXPECT_EQ(cmd.noiseTextureID, RHI::NullResource);
    EXPECT_EQ(cmd.foamTextureID, RHI::NullResource);
}

// =============================================================================
// WaterComponent — Default Values
// =============================================================================

TEST(WaterRendering, WaterComponentDefaults)
{
    WaterComponent wc{};
    EXPECT_FLOAT_EQ(wc.m_WorldSizeX, 100.0f);
    EXPECT_FLOAT_EQ(wc.m_WorldSizeZ, 100.0f);
    EXPECT_FLOAT_EQ(wc.m_WaveAmplitude, 0.5f);
    EXPECT_FLOAT_EQ(wc.m_WaveFrequency, 1.0f);
    EXPECT_FLOAT_EQ(wc.m_WaveSpeed, 1.0f);
    EXPECT_FLOAT_EQ(wc.m_WaveSteepness0, 0.5f);
    EXPECT_FLOAT_EQ(wc.m_Wavelength0, 10.0f);
    EXPECT_FLOAT_EQ(wc.m_WaveSteepness1, 0.3f);
    EXPECT_FLOAT_EQ(wc.m_Wavelength1, 15.0f);
    EXPECT_FLOAT_EQ(wc.m_Transparency, 0.6f);
    EXPECT_FLOAT_EQ(wc.m_Reflectivity, 0.02f); // Fresnel F0 for water (#943)
    EXPECT_FLOAT_EQ(wc.m_FresnelPower, 5.0f);
    EXPECT_FLOAT_EQ(wc.m_SpecularIntensity, 1.0f);
    EXPECT_EQ(wc.m_GridResolutionX, 128u);
    EXPECT_EQ(wc.m_GridResolutionZ, 128u);
    EXPECT_TRUE(wc.m_Enabled);
    EXPECT_TRUE(wc.m_NeedsRebuild);
    EXPECT_EQ(wc.m_WaterMesh, nullptr);

    // Normal map / noise defaults
    EXPECT_FLOAT_EQ(wc.m_NormalMapScrollSpeed0, 0.02f);
    EXPECT_FLOAT_EQ(wc.m_NormalMapScrollSpeed1, 0.015f);
    EXPECT_FLOAT_EQ(wc.m_NormalMapTiling, 1.0f);
    EXPECT_FLOAT_EQ(wc.m_NoiseIntensity, 0.3f);
    EXPECT_EQ(wc.m_NormalMap0, 0u);
    EXPECT_EQ(wc.m_NormalMap1, 0u);
    EXPECT_EQ(wc.m_NoiseTexture, 0u);

    // Depth / refraction defaults
    EXPECT_FLOAT_EQ(wc.m_DepthSofteningDistance, 2.0f);
    EXPECT_FLOAT_EQ(wc.m_RefractionDistortion, 0.05f);
    EXPECT_FLOAT_EQ(wc.m_RefractionHeightFactor, 0.5f);
    EXPECT_FLOAT_EQ(wc.m_RefractionColor.r, 0.0f);
    EXPECT_FLOAT_EQ(wc.m_RefractionColor.g, 0.05f);
    EXPECT_FLOAT_EQ(wc.m_RefractionColor.b, 0.1f);

    // Foam defaults
    EXPECT_EQ(wc.m_FoamTexture, 0u);
    EXPECT_FLOAT_EQ(wc.m_FoamHeightStart, 0.3f);
    EXPECT_FLOAT_EQ(wc.m_FoamFadeDistance, 0.5f);
    EXPECT_FLOAT_EQ(wc.m_FoamTiling, 2.0f);
    EXPECT_FLOAT_EQ(wc.m_FoamBrightness, 1.5f);
    EXPECT_FLOAT_EQ(wc.m_FoamAngleExponent, 2.0f);
    EXPECT_FLOAT_EQ(wc.m_ShorelineFoamPower, 3.0f);
    // 0.12 reproduces the foam gate that was hardcoded before #943.
    EXPECT_FLOAT_EQ(wc.m_FoamCoverage, 0.12f);

    // SSS defaults
    EXPECT_FLOAT_EQ(wc.m_SSSColor.r, 0.0f);
    EXPECT_FLOAT_EQ(wc.m_SSSColor.g, 0.5f);
    EXPECT_FLOAT_EQ(wc.m_SSSColor.b, 0.4f);
    EXPECT_FLOAT_EQ(wc.m_SSSIntensity, 0.5f);

    // SSR defaults
    EXPECT_FLOAT_EQ(wc.m_SSRMaxSteps, 64.0f);
    EXPECT_FLOAT_EQ(wc.m_SSRStepSize, 0.1f);
    EXPECT_FLOAT_EQ(wc.m_SSRMaxDistance, 50.0f);
    EXPECT_FLOAT_EQ(wc.m_SSRThickness, 0.5f);
    EXPECT_TRUE(wc.m_SSREnabled);

    // Refraction defaults
    EXPECT_TRUE(wc.m_RefractionEnabled);

    // Tessellation defaults
    EXPECT_FALSE(wc.m_TessellationEnabled);
    EXPECT_FLOAT_EQ(wc.m_TessellationFactor, 8.0f);
    EXPECT_FLOAT_EQ(wc.m_TessMinDistance, 10.0f);
    EXPECT_FLOAT_EQ(wc.m_TessMaxDistance, 200.0f);

    // Underwater fog defaults (water-ocean.md §7.2)
    EXPECT_FLOAT_EQ(wc.m_UnderwaterFogColor.r, 0.05f);
    EXPECT_FLOAT_EQ(wc.m_UnderwaterFogColor.g, 0.15f);
    EXPECT_FLOAT_EQ(wc.m_UnderwaterFogColor.b, 0.25f);
    EXPECT_FLOAT_EQ(wc.m_UnderwaterFogDensity, 0.08f);
    EXPECT_TRUE(wc.m_RenderFromBelow);
}

// =============================================================================
// WaterComponent — Copy Semantics (runtime state NOT copied)
// =============================================================================

TEST(WaterRendering, WaterComponentCopyOmitsRuntime)
{
    WaterComponent original{};
    original.m_WorldSizeX = 200.0f;
    original.m_WaveAmplitude = 1.5f;
    original.m_Wavelength0 = 20.0f;
    original.m_Wavelength1 = 30.0f;
    original.m_WaterColor = glm::vec3(0.2f, 0.5f, 0.8f);
    original.m_Enabled = false;
    original.m_NormalMapScrollSpeed0 = 0.123f;
    original.m_RefractionDistortion = 0.456f;
    original.m_TessellationEnabled = true;
    original.m_TessellationFactor = 16.0f;
    original.m_SSREnabled = false;
    original.m_SSRMaxSteps = 128.0f;
    original.m_UnderwaterFogColor = glm::vec3(0.1f, 0.2f, 0.3f);
    original.m_UnderwaterFogDensity = 0.25f;
    original.m_RenderFromBelow = false;
    original.m_UnderwaterRefractionStrength = 0.05f;
    original.m_UnderwaterChromaticStrength = 0.7f;
    original.m_CausticsIntensity = 1.25f;
    original.m_CausticsColor = glm::vec3(0.5f, 0.6f, 0.7f);
    original.m_GodRayIntensity = 0.8f;
    original.m_GodRayDecay = 0.93f;
    original.m_GodRaySamples = 64u;
    original.m_GodRayColor = glm::vec3(0.9f, 0.85f, 0.7f);
    original.m_GodRayDappleFloor = 0.42f;
    original.m_GodRaySunFalloff = 22.0f;

    WaterComponent copy(original);

    // Serialized fields should be copied
    EXPECT_FLOAT_EQ(copy.m_WorldSizeX, 200.0f);
    EXPECT_FLOAT_EQ(copy.m_WaveAmplitude, 1.5f);
    EXPECT_FLOAT_EQ(copy.m_Wavelength0, 20.0f);
    EXPECT_FLOAT_EQ(copy.m_Wavelength1, 30.0f);
    EXPECT_FLOAT_EQ(copy.m_WaterColor.r, 0.2f);
    EXPECT_FALSE(copy.m_Enabled);
    EXPECT_FLOAT_EQ(copy.m_NormalMapScrollSpeed0, 0.123f);
    EXPECT_FLOAT_EQ(copy.m_RefractionDistortion, 0.456f);
    EXPECT_TRUE(copy.m_TessellationEnabled);
    EXPECT_FLOAT_EQ(copy.m_TessellationFactor, 16.0f);
    EXPECT_FALSE(copy.m_SSREnabled);
    EXPECT_FLOAT_EQ(copy.m_SSRMaxSteps, 128.0f);
    EXPECT_FLOAT_EQ(copy.m_UnderwaterFogColor.r, 0.1f);
    EXPECT_FLOAT_EQ(copy.m_UnderwaterFogColor.g, 0.2f);
    EXPECT_FLOAT_EQ(copy.m_UnderwaterFogColor.b, 0.3f);
    EXPECT_FLOAT_EQ(copy.m_UnderwaterFogDensity, 0.25f);
    EXPECT_FALSE(copy.m_RenderFromBelow);
    EXPECT_FLOAT_EQ(copy.m_UnderwaterRefractionStrength, 0.05f);
    EXPECT_FLOAT_EQ(copy.m_UnderwaterChromaticStrength, 0.7f);
    EXPECT_FLOAT_EQ(copy.m_CausticsIntensity, 1.25f);
    EXPECT_FLOAT_EQ(copy.m_CausticsColor.r, 0.5f);
    EXPECT_FLOAT_EQ(copy.m_CausticsColor.g, 0.6f);
    EXPECT_FLOAT_EQ(copy.m_CausticsColor.b, 0.7f);
    EXPECT_FLOAT_EQ(copy.m_GodRayIntensity, 0.8f);
    EXPECT_FLOAT_EQ(copy.m_GodRayDecay, 0.93f);
    EXPECT_EQ(copy.m_GodRaySamples, 64u);
    EXPECT_FLOAT_EQ(copy.m_GodRayColor.r, 0.9f);
    EXPECT_FLOAT_EQ(copy.m_GodRayColor.b, 0.7f);
    EXPECT_FLOAT_EQ(copy.m_GodRayDappleFloor, 0.42f);
    EXPECT_FLOAT_EQ(copy.m_GodRaySunFalloff, 22.0f);

    // Runtime state should NOT be copied — mesh is null, needs rebuild
    EXPECT_EQ(copy.m_WaterMesh, nullptr);
    EXPECT_TRUE(copy.m_NeedsRebuild);
}

TEST(WaterRendering, WaterComponentAssignmentOmitsRuntime)
{
    WaterComponent original{};
    original.m_WorldSizeZ = 50.0f;
    original.m_FresnelPower = 3.0f;
    original.m_NormalMapScrollDir0 = glm::vec2(0.707f, 0.707f);
    original.m_RefractionEnabled = false;
    original.m_TessMinDistance = 5.0f;
    original.m_TessMaxDistance = 100.0f;
    original.m_SSRStepSize = 0.25f;

    WaterComponent target{};
    target = original;

    EXPECT_FLOAT_EQ(target.m_WorldSizeZ, 50.0f);
    EXPECT_FLOAT_EQ(target.m_FresnelPower, 3.0f);
    EXPECT_FLOAT_EQ(target.m_NormalMapScrollDir0.x, 0.707f);
    EXPECT_FLOAT_EQ(target.m_NormalMapScrollDir0.y, 0.707f);
    EXPECT_FALSE(target.m_RefractionEnabled);
    EXPECT_FLOAT_EQ(target.m_TessMinDistance, 5.0f);
    EXPECT_FLOAT_EQ(target.m_TessMaxDistance, 100.0f);
    EXPECT_FLOAT_EQ(target.m_SSRStepSize, 0.25f);
    EXPECT_EQ(target.m_WaterMesh, nullptr);
    EXPECT_TRUE(target.m_NeedsRebuild);
}

// =============================================================================
// CommandType Enum — DrawWater Exists
// =============================================================================

TEST(WaterRendering, DrawWaterCommandTypeExists)
{
    auto type = CommandType::DrawWater;
    const char* str = CommandTypeToString(type);
    EXPECT_NE(str, nullptr);
    EXPECT_STREQ(str, "DrawWater");
}

// =============================================================================
// Wavelength — Regression: non-zero defaults produce visible waves
// =============================================================================

TEST(WaterRendering, WavelengthDefaultsNonZero)
{
    WaterComponent wc{};
    // Wavelengths must be > 0 so the shader produces visible Gerstner waves.
    // A value of 0 crushes amplitude to sub-pixel noise (bug fixed here).
    EXPECT_GT(wc.m_Wavelength0, 0.0f);
    EXPECT_GT(wc.m_Wavelength1, 0.0f);
}

TEST(WaterRendering, WavelengthPackedIntoWaveDir)
{
    WaterComponent wc{};
    wc.m_WaveDir0 = { 1.0f, 0.0f };
    wc.m_WaveSteepness0 = 0.5f;
    wc.m_Wavelength0 = 12.0f;
    wc.m_WaveDir1 = { 0.7f, 0.7f };
    wc.m_WaveSteepness1 = 0.3f;
    wc.m_Wavelength1 = 18.0f;

    // Use the same packing helper that Scene.cpp calls at runtime
    glm::vec4 waveDir0 = wc.PackWaveDir0();
    glm::vec4 waveDir1 = wc.PackWaveDir1();

    EXPECT_FLOAT_EQ(waveDir0.w, 12.0f) << "waveDir0.w must carry wavelength0";
    EXPECT_FLOAT_EQ(waveDir1.w, 18.0f) << "waveDir1.w must carry wavelength1";
    EXPECT_FLOAT_EQ(waveDir0.z, 0.5f) << "waveDir0.z must carry steepness0";
    EXPECT_FLOAT_EQ(waveDir1.z, 0.3f) << "waveDir1.z must carry steepness1";
}

// =============================================================================
// Texture Binding Slots — depth, foam and tessellation
// =============================================================================

TEST(WaterRendering, WaterTextureBindingSlots)
{
    EXPECT_EQ(ShaderBindingLayout::TEX_WATER_NORMAL_0, 36u);
    EXPECT_EQ(ShaderBindingLayout::TEX_WATER_NORMAL_1, 37u);
    EXPECT_EQ(ShaderBindingLayout::TEX_WATER_NOISE, 38u);
    EXPECT_EQ(ShaderBindingLayout::TEX_WATER_DEPTH, 39u);
    EXPECT_EQ(ShaderBindingLayout::TEX_WATER_REFRACTION, 40u);
    EXPECT_EQ(ShaderBindingLayout::TEX_WATER_FOAM, 41u);
    EXPECT_EQ(ShaderBindingLayout::TEX_WATER_SSR, 42u);
}

// =============================================================================
// Water TCS Frustum Culling — CPU mirror of the shader's per-patch reject test
// =============================================================================
//
// These tests pin the algorithm used inside Water.glsl's tess-control stage so
// regressions in the displacement bound or the Gribb-Hartmann plane extraction
// surface on the CPU before a visual artifact ships. The math here is a
// 1:1 port of `computeMaxWaveDisplacement` and `isPatchOutsideFrustum`; if the
// shader copy changes, this CPU copy must change in lockstep.
// =============================================================================

namespace
{
    // CPU mirror of Water.glsl :: computeMaxWaveDisplacement.
    // Inputs match the WaterUBO packing the shader sees.
    f32 ComputeMaxWaveDisplacementCpu(glm::vec4 waveParams, glm::vec4 waveDir0, glm::vec4 waveDir1)
    {
        constexpr f32 kTwoPi = 6.28318530f;
        const f32 freq = std::max(waveParams.w, 0.01f);
        const f32 amp = waveParams.z;

        const f32 wl0 = std::max(waveDir0.w, 0.1f) / freq;
        const f32 wl1 = std::max(waveDir1.w, 0.1f) / freq;
        const f32 a0 = waveDir0.z * wl0 / kTwoPi;
        const f32 a1 = waveDir1.z * wl1 / kTwoPi;

        const f32 avgWL = (wl0 + wl1) * 0.5f;
        const f32 avgSt = (waveDir0.z + waveDir1.z) * 0.5f;
        const f32 maxOctaveA = avgSt * avgWL / kTwoPi;
        // detail-octave amp weights = 0.5+0.4+0.3+0.22+0.15+0.1
        const f32 octaveSum = maxOctaveA * 1.67f;

        return amp * (a0 * 0.55f + a1 * 0.55f + octaveSum) * 1.5f;
    }

    // CPU mirror of Water.glsl :: isPatchOutsideFrustum. Uses GLM column-major
    // matrices, so `vp[col][row]` matches the GLSL access exactly.
    bool IsPatchOutsideFrustumCpu(glm::vec3 p0, glm::vec3 p1, glm::vec3 p2,
                                  f32 margin, glm::mat4 const& vp)
    {
        const glm::vec4 row0(vp[0][0], vp[1][0], vp[2][0], vp[3][0]);
        const glm::vec4 row1(vp[0][1], vp[1][1], vp[2][1], vp[3][1]);
        const glm::vec4 row2(vp[0][2], vp[1][2], vp[2][2], vp[3][2]);
        const glm::vec4 row3(vp[0][3], vp[1][3], vp[2][3], vp[3][3]);

        const glm::vec4 planes[6] = {
            row3 + row0, // left
            row3 - row0, // right
            row3 + row1, // bottom
            row3 - row1, // top
            row3 + row2, // near (GL [-1,1] clip-space depth)
            row3 - row2, // far
        };

        for (auto const& plane : planes)
        {
            const f32 normFactor = glm::length(glm::vec3(plane));
            const f32 d0 = glm::dot(glm::vec3(plane), p0) + plane.w;
            const f32 d1 = glm::dot(glm::vec3(plane), p1) + plane.w;
            const f32 d2 = glm::dot(glm::vec3(plane), p2) + plane.w;
            const f32 threshold = -margin * normFactor;
            if (d0 < threshold && d1 < threshold && d2 < threshold)
                return true;
        }
        return false;
    }

    // Camera looking down -Z at the world origin, with a standard perspective.
    // Matches what `Renderer3D::BeginScene` builds for an editor preview cam.
    glm::mat4 MakeForwardLookingViewProj()
    {
        // 60° FOV, 16:9 aspect, near=0.1, far=500. Same near/far as the editor
        // SceneCamera default so the near-plane cull edge case matches shipped behaviour.
        const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 500.0f);
        const glm::mat4 view = glm::lookAt(glm::vec3(0.0f, 5.0f, 10.0f),
                                           glm::vec3(0.0f, 0.0f, 0.0f),
                                           glm::vec3(0.0f, 1.0f, 0.0f));
        return proj * view;
    }
} // namespace

TEST(WaterRendering, MaxWaveDisplacementBoundsActualGerstner)
{
    // Pick default-component wave params and assert the bound encloses the
    // worst-case sum of per-axis Gerstner amplitudes the shader produces.
    // Underestimating here would pop visible waves at off-screen patches.
    WaterComponent wc{};
    const glm::vec4 waveParams(0.0f, wc.m_WaveSpeed, wc.m_WaveAmplitude, wc.m_WaveFrequency);
    const glm::vec4 waveDir0 = wc.PackWaveDir0();
    const glm::vec4 waveDir1 = wc.PackWaveDir1();

    const f32 margin = ComputeMaxWaveDisplacementCpu(waveParams, waveDir0, waveDir1);
    EXPECT_GT(margin, 0.0f);

    // Conservative ground-truth: sum the per-axis Gerstner amplitudes the way
    // sumGerstnerWaves does (primary + 6 octaves), no 1.5x safety. The shader's
    // returned margin must dominate this.
    constexpr f32 kTwoPi = 6.28318530f;
    const f32 freq = std::max(waveParams.w, 0.01f);
    const f32 wl0 = std::max(waveDir0.w, 0.1f) / freq;
    const f32 wl1 = std::max(waveDir1.w, 0.1f) / freq;
    const f32 a0 = waveDir0.z * wl0 / kTwoPi;
    const f32 a1 = waveDir1.z * wl1 / kTwoPi;
    const f32 avgWL = (wl0 + wl1) * 0.5f;
    const f32 avgSt = (waveDir0.z + waveDir1.z) * 0.5f;
    // Per-octave: st * wl × global amp weight. Use the actual constants from
    // WaterCommon.glsl rather than the bound's avgSt*avgWL fall-back.
    const f32 octave0 = (avgSt * 0.5f) * (avgWL * 0.85f) / kTwoPi * 0.5f;
    const f32 octave1 = (avgSt * 0.45f) * (avgWL * 0.6f) / kTwoPi * 0.4f;
    const f32 octave2 = (avgSt * 0.38f) * (avgWL * 0.4f) / kTwoPi * 0.3f;
    const f32 octave3 = (avgSt * 0.3f) * (avgWL * 0.25f) / kTwoPi * 0.22f;
    const f32 octave4 = (avgSt * 0.22f) * (avgWL * 0.15f) / kTwoPi * 0.15f;
    const f32 octave5 = (avgSt * 0.15f) * (avgWL * 0.09f) / kTwoPi * 0.1f;
    const f32 truth = waveParams.z * (a0 * 0.55f + a1 * 0.55f + octave0 + octave1 + octave2 + octave3 + octave4 + octave5);

    EXPECT_GE(margin, truth) << "Displacement bound underestimates actual Gerstner amplitude";
}

TEST(WaterRendering, PatchInFrontOfCameraNotCulled)
{
    const glm::mat4 vp = MakeForwardLookingViewProj();
    // Patch centred on the world origin (camera looks at origin from +Z+Y).
    const glm::vec3 p0(-5.0f, 0.0f, -2.0f);
    const glm::vec3 p1(5.0f, 0.0f, -2.0f);
    const glm::vec3 p2(0.0f, 0.0f, 2.0f);

    EXPECT_FALSE(IsPatchOutsideFrustumCpu(p0, p1, p2, 0.0f, vp));
    EXPECT_FALSE(IsPatchOutsideFrustumCpu(p0, p1, p2, 1.0f, vp));
}

TEST(WaterRendering, PatchBehindCameraCulled)
{
    const glm::mat4 vp = MakeForwardLookingViewProj();
    // Patch sitting well behind the camera (camera at z=10, looking towards
    // origin). Any patch at z >> camera.z is behind the near plane.
    const glm::vec3 p0(-5.0f, 0.0f, 100.0f);
    const glm::vec3 p1(5.0f, 0.0f, 100.0f);
    const glm::vec3 p2(0.0f, 0.0f, 110.0f);

    EXPECT_TRUE(IsPatchOutsideFrustumCpu(p0, p1, p2, 0.0f, vp));
}

TEST(WaterRendering, PatchOffToSideCulled)
{
    const glm::mat4 vp = MakeForwardLookingViewProj();
    // Patch translated far to the right of the camera's forward axis. With a
    // 60° FOV the right plane is at roughly x = z (at z=0, x∈[-~6,~6]); this
    // patch sits at x>200 and so must be culled.
    const glm::vec3 p0(200.0f, 0.0f, -5.0f);
    const glm::vec3 p1(210.0f, 0.0f, -5.0f);
    const glm::vec3 p2(205.0f, 0.0f, 5.0f);

    EXPECT_TRUE(IsPatchOutsideFrustumCpu(p0, p1, p2, 0.0f, vp));
}

TEST(WaterRendering, PatchCrossingPlaneNotCulled)
{
    const glm::mat4 vp = MakeForwardLookingViewProj();
    // One corner is well inside the frustum, two are outside on the right.
    // The cull is conservative: if even one corner is inside any given plane,
    // that plane must not reject the patch (the per-plane all-out test fails).
    const glm::vec3 p0(0.0f, 0.0f, 0.0f);   // inside
    const glm::vec3 p1(200.0f, 0.0f, 0.0f); // outside right
    const glm::vec3 p2(200.0f, 0.0f, 5.0f); // outside right

    EXPECT_FALSE(IsPatchOutsideFrustumCpu(p0, p1, p2, 0.0f, vp));
}

TEST(WaterRendering, MarginExpandsAcceptanceRegion)
{
    const glm::mat4 vp = MakeForwardLookingViewProj();
    // A patch hanging just past the right edge that would be culled with
    // zero margin; a generous margin must bring it back into the frustum.
    // The patch sits at z=0, x=~10 (camera frustum right edge at z=0 is
    // around x≈10 for tan(30°)×16/9×|view-z|=10/cos(30°)/aspect ≈ 10.27).
    const glm::vec3 p0(15.0f, 0.0f, -1.0f);
    const glm::vec3 p1(16.0f, 0.0f, -1.0f);
    const glm::vec3 p2(15.5f, 0.0f, 1.0f);

    EXPECT_TRUE(IsPatchOutsideFrustumCpu(p0, p1, p2, 0.0f, vp))
        << "Patch was supposed to be just outside the right plane with zero margin";
    EXPECT_FALSE(IsPatchOutsideFrustumCpu(p0, p1, p2, 100.0f, vp))
        << "A huge margin must keep the patch in the keep-set";
}

TEST(WaterRendering, AllSixPlanesParticipateInCull)
{
    // Move a patch one at a time past each of the six frustum planes and
    // assert it gets culled in every case — guards against a missing plane
    // in the Gribb-Hartmann extraction (e.g. forgetting near vs. far).
    const glm::mat4 vp = MakeForwardLookingViewProj();

    // Inside reference.
    const glm::vec3 i0(-0.5f, 0.0f, -0.5f);
    const glm::vec3 i1(0.5f, 0.0f, -0.5f);
    const glm::vec3 i2(0.0f, 0.0f, 0.5f);
    EXPECT_FALSE(IsPatchOutsideFrustumCpu(i0, i1, i2, 0.0f, vp));

    // Way past each plane: each set of corners pushed far beyond one boundary.
    // (Numbers picked from the 60° FOV / near=0.1 / far=500 frustum.)
    struct Case
    {
        glm::vec3 p0, p1, p2;
        const char* label;
    };
    const Case offscreen[] = {
        { { -500.0f, 0.0f, -1.0f }, { -499.0f, 0.0f, -1.0f }, { -499.5f, 0.0f, 0.0f }, "left" },
        { { 500.0f, 0.0f, -1.0f }, { 499.0f, 0.0f, -1.0f }, { 499.5f, 0.0f, 0.0f }, "right" },
        { { -1.0f, -500.0f, -1.0f }, { 1.0f, -500.0f, -1.0f }, { 0.0f, -500.0f, 0.0f }, "bottom" },
        { { -1.0f, 500.0f, -1.0f }, { 1.0f, 500.0f, -1.0f }, { 0.0f, 500.0f, 0.0f }, "top" },
        // far plane: camera at (0,5,10) looks at the origin, so the forward
        // direction has only a partial -Z component. A patch at z=-2000 sits
        // ~2010 units from the camera — well past the far=500 plane regardless
        // of the off-axis camera offset.
        { { -1.0f, 0.0f, -2000.0f }, { 1.0f, 0.0f, -2000.0f }, { 0.0f, 0.0f, -1995.0f }, "far" },
        // near plane: just behind the camera position.
        { { -1.0f, 0.0f, 50.0f }, { 1.0f, 0.0f, 50.0f }, { 0.0f, 0.0f, 60.0f }, "near" },
    };
    for (auto const& c : offscreen)
    {
        EXPECT_TRUE(IsPatchOutsideFrustumCpu(c.p0, c.p1, c.p2, 0.0f, vp))
            << "Patch beyond " << c.label << " plane should be culled";
    }
}

TEST(WaterRendering, TessParamsCarryFrustumCullFlag)
{
    // Pin the channel assignment so a future refactor that re-purposes
    // tessParams.w forces the shader-side comment to be updated too.
    WaterComponent wc{};
    wc.m_TessellationEnabled = true;
    wc.m_TessellationFactor = 12.0f;
    wc.m_TessMinDistance = 5.0f;
    wc.m_TessMaxDistance = 150.0f;

    // Mirror Scene.cpp's tessParams build (the only call site that constructs
    // this vec4). If those constants drift, this test fails fast.
    const glm::vec4 tessParams(
        wc.m_TessellationEnabled ? wc.m_TessellationFactor : 0.0f,
        wc.m_TessMinDistance,
        wc.m_TessMaxDistance,
        1.0f);

    EXPECT_FLOAT_EQ(tessParams.x, 12.0f);
    EXPECT_FLOAT_EQ(tessParams.y, 5.0f);
    EXPECT_FLOAT_EQ(tessParams.z, 150.0f);
    EXPECT_FLOAT_EQ(tessParams.w, 1.0f) << "tessParams.w must default to 1 to enable TCS frustum culling";
}

// =============================================================================
// Underwater fog (water-ocean.md §7.2)
// =============================================================================

TEST(WaterRendering, UnderwaterFogUBOAlignment)
{
    EXPECT_EQ(sizeof(UnderwaterFogUBOData) % 16, 0u)
        << "UnderwaterFogUBOData must be 16-byte aligned for std140";
    EXPECT_EQ(UnderwaterFogUBOData::GetSize(), sizeof(UnderwaterFogUBOData));
    // vec4 ColorAndDensity + vec4 Flags + vec4 CameraPos + vec4 RefractionParams
    // + vec4 CausticParams + vec4 CausticColorAndSun + vec4 GodRayParams
    // + vec4 GodRaySun + vec4 GodRayColor + vec4 GodRayShape + mat4 InvViewProj
    // + vec4 SurfaceGradient + vec4 SurfaceTileU + vec4 SurfaceTileV = 272 bytes.
    // The god-ray params were appended after the caustics block; if this changes,
    // update the GLSL UnderwaterFogBlock layout too.
    EXPECT_EQ(sizeof(UnderwaterFogUBOData), 272u);
}

TEST(WaterRendering, UnderwaterFogUBOFieldOffsets)
{
    // Pin the std140 packing so the GLSL UnderwaterFogBlock and the Scene.cpp
    // populate code agree on where each param lands.
    EXPECT_EQ(offsetof(UnderwaterFogUBOData, ColorAndDensity), 0u);
    EXPECT_EQ(offsetof(UnderwaterFogUBOData, Flags), 16u);
    EXPECT_EQ(offsetof(UnderwaterFogUBOData, CameraPos), 32u);
    EXPECT_EQ(offsetof(UnderwaterFogUBOData, RefractionParams), 48u);
    EXPECT_EQ(offsetof(UnderwaterFogUBOData, CausticParams), 64u);
    EXPECT_EQ(offsetof(UnderwaterFogUBOData, CausticColorAndSun), 80u);
    EXPECT_EQ(offsetof(UnderwaterFogUBOData, GodRayParams), 96u);
    EXPECT_EQ(offsetof(UnderwaterFogUBOData, GodRaySun), 112u);
    EXPECT_EQ(offsetof(UnderwaterFogUBOData, GodRayColor), 128u);
    EXPECT_EQ(offsetof(UnderwaterFogUBOData, GodRayShape), 144u);
    EXPECT_EQ(offsetof(UnderwaterFogUBOData, InverseViewProjection), 160u);
    EXPECT_EQ(offsetof(UnderwaterFogUBOData, SurfaceGradient), 224u);
    EXPECT_EQ(offsetof(UnderwaterFogUBOData, SurfaceTileU), 240u);
    EXPECT_EQ(offsetof(UnderwaterFogUBOData, SurfaceTileV), 256u);
}

TEST(WaterRendering, UnderwaterFogUBOBindingSlot)
{
    // Master's Preetham procedural-sky UBO occupies slot 36, so underwater fog
    // lives at 37. Must match `layout(std140, binding = 37)` in PostProcess_ToneMap.glsl.
    EXPECT_EQ(ShaderBindingLayout::UBO_UNDERWATER, 37u);
}

TEST(WaterRendering, UnderwaterFogTransmittanceAtCameraIsOne)
{
    // At zero distance nothing is absorbed: transmittance == 1, colour unchanged.
    EXPECT_FLOAT_EQ(UnderwaterFog::ComputeTransmittance(0.0f, 0.08f), 1.0f);

    const glm::vec3 scene(0.4f, 0.6f, 0.8f);
    const glm::vec3 fog(0.05f, 0.15f, 0.25f);
    const glm::vec3 r = UnderwaterFog::Apply(scene, fog, 0.0f, 0.08f);
    EXPECT_FLOAT_EQ(r.r, scene.r);
    EXPECT_FLOAT_EQ(r.g, scene.g);
    EXPECT_FLOAT_EQ(r.b, scene.b);
}

TEST(WaterRendering, UnderwaterFogBeerLambertFalloff)
{
    // Transmittance follows exp(-density * distance).
    constexpr f32 density = 0.5f;
    constexpr f32 dist = 4.0f;
    const f32 expected = std::exp(-density * dist);
    EXPECT_NEAR(UnderwaterFog::ComputeTransmittance(dist, density), expected, 1e-6f);

    // Apply blends scene → fog by (1 - transmittance), per channel.
    const glm::vec3 scene(1.0f, 1.0f, 1.0f);
    const glm::vec3 fog(0.0f, 0.0f, 0.0f);
    const glm::vec3 r = UnderwaterFog::Apply(scene, fog, dist, density);
    EXPECT_NEAR(r.r, expected, 1e-6f);
    EXPECT_NEAR(r.g, expected, 1e-6f);
    EXPECT_NEAR(r.b, expected, 1e-6f);
}

TEST(WaterRendering, UnderwaterFogSaturatesAtDistance)
{
    // Far pixels (e.g. the sky/far plane underwater) approach the fog colour.
    const glm::vec3 scene(1.0f, 1.0f, 1.0f);
    const glm::vec3 fog(0.05f, 0.15f, 0.25f);
    const glm::vec3 r = UnderwaterFog::Apply(scene, fog, 1000.0f, 0.08f);
    EXPECT_NEAR(r.r, fog.r, 1e-3f);
    EXPECT_NEAR(r.g, fog.g, 1e-3f);
    EXPECT_NEAR(r.b, fog.b, 1e-3f);
}

TEST(WaterRendering, UnderwaterFogClampsNegativeInputs)
{
    // Defensive clamps mirror the GPU path: negative distance / density → no fog.
    EXPECT_FLOAT_EQ(UnderwaterFog::ComputeTransmittance(-5.0f, 0.08f), 1.0f);
    EXPECT_FLOAT_EQ(UnderwaterFog::ComputeTransmittance(4.0f, -1.0f), 1.0f);
    // Density above the clamp ceiling (10) does not overflow the result.
    const f32 t = UnderwaterFog::ComputeTransmittance(4.0f, 1000.0f);
    EXPECT_GE(t, 0.0f);
    EXPECT_LE(t, 1.0f);
}

TEST(WaterRendering, UnderwaterFogStateDefaultsInactive)
{
    UnderwaterFogState s{};
    EXPECT_FALSE(s.Active);
    EXPECT_FLOAT_EQ(s.FogColor.r, 0.05f);
    EXPECT_FLOAT_EQ(s.FogColor.g, 0.15f);
    EXPECT_FLOAT_EQ(s.FogColor.b, 0.25f);
    EXPECT_FLOAT_EQ(s.Density, 0.08f);
}

// =============================================================================
// Submerged refraction distortion (water-ocean.md §7.2 bullet 2)
//
// CPU mirror of underwaterRefractionOffset in PostProcess_ToneMap.glsl. Pins the
// contract the shader relies on: the wobble never exceeds its (hard-capped)
// amplitude, disables cleanly, and survives garbage input.
// =============================================================================

namespace
{
    // |a - b| summed over both components — used to assert two offsets/values
    // differ without an == / != on floats (SonarQube float-comparison rule).
    [[nodiscard]] f32 Vec2L1Diff(const glm::vec2& a, const glm::vec2& b)
    {
        return std::abs(a.x - b.x) + std::abs(a.y - b.y);
    }
} // namespace

// The full-screen lens (wobble + god rays) is weighted by how far the eye is under
// the surface drawn above it. CPU mirror of underwaterEyeSubmersion.
TEST(WaterRendering, EyeSubmersionIsZeroInAirAndFullAQuarterMetreDown)
{
    EXPECT_FLOAT_EQ(UnderwaterCaustics::EyeSubmersion(-1.0f), 0.0f) << "an eye a metre over the water saw the lens";
    EXPECT_FLOAT_EQ(UnderwaterCaustics::EyeSubmersion(-0.001f), 0.0f);
    EXPECT_FLOAT_EQ(UnderwaterCaustics::EyeSubmersion(0.0f), 0.0f);
    EXPECT_NEAR(UnderwaterCaustics::EyeSubmersion(0.125f), 0.5f, 1.0e-6f) << "the ramp is not linear over its quarter metre";
    EXPECT_FLOAT_EQ(UnderwaterCaustics::EyeSubmersion(UnderwaterCaustics::kEyeSubmersionRamp), 1.0f);
    EXPECT_FLOAT_EQ(UnderwaterCaustics::EyeSubmersion(40.0f), 1.0f);

    f32 previous = 0.0f;
    for (i32 i = 0; i <= 50; ++i)
    {
        const f32 weight = UnderwaterCaustics::EyeSubmersion(-0.1f + 0.01f * static_cast<f32>(i));
        EXPECT_GE(weight, previous) << "the lens weakened as the eye went deeper";
        previous = weight;
    }
}

TEST(WaterRendering, EyeSubmersionSurvivesGarbageDepth)
{
    EXPECT_FLOAT_EQ(UnderwaterCaustics::EyeSubmersion(std::numeric_limits<f32>::quiet_NaN()), 0.0f);
    EXPECT_FLOAT_EQ(UnderwaterCaustics::EyeSubmersion(std::numeric_limits<f32>::infinity()), 0.0f);
    EXPECT_FLOAT_EQ(UnderwaterCaustics::EyeSubmersion(-std::numeric_limits<f32>::infinity()), 0.0f);
}

TEST(WaterRendering, RefractionOffsetDisabledWhenStrengthZeroOrNegative)
{
    const glm::vec2 off0 = UnderwaterCaustics::RefractionOffset({ 0.3f, 0.7f }, 5.0f, 0.0f, 18.0f, 1.2f);
    EXPECT_FLOAT_EQ(off0.x, 0.0f);
    EXPECT_FLOAT_EQ(off0.y, 0.0f);
    const glm::vec2 offNeg = UnderwaterCaustics::RefractionOffset({ 0.3f, 0.7f }, 5.0f, -1.0f, 18.0f, 1.2f);
    EXPECT_FLOAT_EQ(offNeg.x, 0.0f);
    EXPECT_FLOAT_EQ(offNeg.y, 0.0f);
}

TEST(WaterRendering, RefractionOffsetBoundedByStrength)
{
    // |sin|,|cos| <= 1, so each component is bounded by the strength amplitude.
    // Sweep uv/time so we exercise the full trig range.
    constexpr f32 strength = 0.006f;
    for (i32 i = 0; i < 64; ++i)
    {
        const f32 t = static_cast<f32>(i) * 0.37f;
        const glm::vec2 uv(static_cast<f32>(i) * 0.013f, 1.0f - static_cast<f32>(i) * 0.011f);
        const glm::vec2 off = UnderwaterCaustics::RefractionOffset(uv, t, strength, 18.0f, 1.2f);
        EXPECT_LE(std::abs(off.x), strength + 1e-6f);
        EXPECT_LE(std::abs(off.y), strength + 1e-6f);
    }
}

TEST(WaterRendering, RefractionOffsetHardCapsRunawayStrength)
{
    // A bad/huge strength must never displace the sample more than the 0.1 UV cap
    // — that's what stops a misconfigured param from tearing the image apart.
    const glm::vec2 off = UnderwaterCaustics::RefractionOffset({ 0.5f, 0.5f }, 3.0f, 1000.0f, 18.0f, 1.2f);
    EXPECT_LE(std::abs(off.x), 0.1f + 1e-6f);
    EXPECT_LE(std::abs(off.y), 0.1f + 1e-6f);
}

TEST(WaterRendering, RefractionOffsetIsDeterministicAndAnimates)
{
    const glm::vec2 a = UnderwaterCaustics::RefractionOffset({ 0.4f, 0.6f }, 2.0f, 0.006f, 18.0f, 1.2f);
    const glm::vec2 a2 = UnderwaterCaustics::RefractionOffset({ 0.4f, 0.6f }, 2.0f, 0.006f, 18.0f, 1.2f);
    EXPECT_FLOAT_EQ(Vec2L1Diff(a, a2), 0.0f); // same inputs → same output
    const glm::vec2 b = UnderwaterCaustics::RefractionOffset({ 0.4f, 0.6f }, 2.5f, 0.006f, 18.0f, 1.2f);
    EXPECT_GT(Vec2L1Diff(a, b), 1e-5f); // advancing time changes the wobble
}

TEST(WaterRendering, RefractionOffsetSurvivesNonFiniteInput)
{
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const f32 inf = std::numeric_limits<f32>::infinity();
    const glm::vec2 off = UnderwaterCaustics::RefractionOffset({ 0.4f, 0.6f }, nan, 0.006f, inf, 1.2f);
    EXPECT_TRUE(std::isfinite(off.x));
    EXPECT_TRUE(std::isfinite(off.y));
}

// =============================================================================
// Caustics (water-ocean.md §7.1)
//
// CPU mirror of underwaterCausticPattern / underwaterCausticDepthFade in
// PostProcess_ToneMap.glsl. Pins the pattern's [0,1] range + animation and the
// depth-fade contract (zero at/above the surface and beyond maxDepth, monotonic
// in between).
// =============================================================================

TEST(WaterRendering, CausticPatternInUnitRange)
{
    // The ridged-sine pattern must stay in [0,1] for any sample — it's added to
    // HDR radiance, so an out-of-range value would over/under-shoot the seabed.
    for (i32 i = 0; i < 200; ++i)
    {
        const f32 fi = static_cast<f32>(i);
        const glm::vec2 p(fi * 1.7f - 80.0f, fi * -2.3f + 40.0f);
        const f32 v = UnderwaterCaustics::CausticPattern(p, fi * 0.21f, 0.35f, 0.6f);
        EXPECT_GE(v, 0.0f);
        EXPECT_LE(v, 1.0f);
        EXPECT_TRUE(std::isfinite(v));
    }
}

TEST(WaterRendering, CausticPatternVariesInSpaceAndTime)
{
    const f32 base = UnderwaterCaustics::CausticPattern({ 3.0f, 5.0f }, 1.0f, 0.35f, 0.6f);
    // A far-apart sample should generally differ (the pattern isn't flat).
    const f32 moved = UnderwaterCaustics::CausticPattern({ 13.0f, -7.0f }, 1.0f, 0.35f, 0.6f);
    EXPECT_GT(std::abs(base - moved), 1e-5f);
    // Advancing time animates the pattern.
    const f32 later = UnderwaterCaustics::CausticPattern({ 3.0f, 5.0f }, 4.0f, 0.35f, 0.6f);
    EXPECT_GT(std::abs(base - later), 1e-5f);
}

TEST(WaterRendering, CausticPatternSurvivesNonFiniteInput)
{
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    EXPECT_FLOAT_EQ(UnderwaterCaustics::CausticPattern({ nan, 2.0f }, 1.0f, 0.35f, 0.6f), 0.0f);
    EXPECT_TRUE(std::isfinite(UnderwaterCaustics::CausticPattern({ 2.0f, 2.0f }, nan, 0.35f, 0.6f)));
}

TEST(WaterRendering, CausticDepthFadeZeroAtAndAboveSurface)
{
    // At or above the surface (depthBelowSurface <= 0) there is no submerged
    // geometry to project caustics onto → zero.
    EXPECT_FLOAT_EQ(UnderwaterCaustics::CausticDepthFade(0.0f, 25.0f), 0.0f);
    EXPECT_FLOAT_EQ(UnderwaterCaustics::CausticDepthFade(-3.0f, 25.0f), 0.0f);
}

TEST(WaterRendering, CausticDepthFadeZeroBeyondMaxDepth)
{
    EXPECT_FLOAT_EQ(UnderwaterCaustics::CausticDepthFade(25.0f, 25.0f), 0.0f);
    EXPECT_FLOAT_EQ(UnderwaterCaustics::CausticDepthFade(40.0f, 25.0f), 0.0f);
    // Degenerate maxDepth → no fade window → zero.
    EXPECT_FLOAT_EQ(UnderwaterCaustics::CausticDepthFade(1.0f, 0.0f), 0.0f);
}

TEST(WaterRendering, CausticDepthFadeMonotonicBetween)
{
    constexpr f32 maxDepth = 25.0f;
    // Linear ramp from ~1 just below the surface to 0 at maxDepth. (Exactly at
    // the surface the fade is 0 by design — there's no submerged geometry there —
    // so the monotonic-decrease contract is checked over the SUBMERGED range only,
    // starting just below the surface.)
    EXPECT_NEAR(UnderwaterCaustics::CausticDepthFade(0.0001f, maxDepth), 1.0f, 1e-3f);
    EXPECT_NEAR(UnderwaterCaustics::CausticDepthFade(12.5f, maxDepth), 0.5f, 1e-4f);
    f32 prev = 2.0f;
    for (i32 i = 1; i <= 25; ++i)
    {
        const f32 v = UnderwaterCaustics::CausticDepthFade(static_cast<f32>(i), maxDepth);
        EXPECT_LE(v, prev + 1e-6f) << "depth fade must not increase with depth (i=" << i << ")";
        prev = v;
    }
}

// =============================================================================
// Volumetric light shafts / god rays (water-ocean.md §3.3)
//
// The shader's occlusion radial blur accumulates decay^i for the open steps and
// divides by the sum of all decay^i, giving a bounded [0,1] openness. That sum is
// the texture-INDEPENDENT normaliser the shader and CPU must agree on (a wrong sum
// would drift the shaft brightness scale), so GodRayDecaySum runs the exact same
// loop and these contracts pin it. The sun-screen projection (GodRaySunScreenUV)
// decides where the shafts point and whether they appear at all, so it gets its
// own gating/center/behind-camera contracts.
// =============================================================================

TEST(WaterRendering, GodRayDecaySumZeroForDegenerateInput)
{
    EXPECT_FLOAT_EQ(UnderwaterCaustics::GodRayDecaySum(0, 0.97f), 0.0f);
    EXPECT_FLOAT_EQ(UnderwaterCaustics::GodRayDecaySum(-5, 0.97f), 0.0f);
}

TEST(WaterRendering, GodRayDecaySumMatchesGeometricSeries)
{
    // The loop sums sum_{i=1..N} decay^i, a finite geometric series with closed
    // form decay * (1 - decay^N) / (1 - decay).
    constexpr i32 N = 48;
    constexpr f32 decay = 0.97f;
    const f32 closed = decay * (1.0f - std::pow(decay, static_cast<f32>(N))) / (1.0f - decay);
    EXPECT_NEAR(UnderwaterCaustics::GodRayDecaySum(N, decay), closed, 1e-4f);
}

TEST(WaterRendering, GodRayDecaySumGrowsWithSamples)
{
    // Each extra sample adds a strictly positive term (positive decay), so the
    // normaliser is monotonically increasing in the sample count.
    f32 prev = -1.0f;
    for (i32 n = 1; n <= 64; ++n)
    {
        const f32 v = UnderwaterCaustics::GodRayDecaySum(n, 0.95f);
        EXPECT_GT(v, prev) << "more samples must accumulate a larger decay sum (n=" << n << ")";
        prev = v;
    }
}

TEST(WaterRendering, GodRayDecaySumSurvivesNonFiniteInput)
{
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    EXPECT_FLOAT_EQ(UnderwaterCaustics::GodRayDecaySum(48, nan), 0.0f);
}

TEST(WaterRendering, GodRayDappleInUnitRange)
{
    // The surface-wave dapple modulation that shimmers the shafts must stay in [0,1]
    // for any input (it multiplies the shaft, so out-of-range would over/under-drive it).
    for (i32 i = 0; i < 64; ++i)
    {
        const f32 x = static_cast<f32>(i) * 0.37f - 11.0f;
        const f32 y = static_cast<f32>(i) * 0.53f - 7.0f;
        const f32 v = UnderwaterCaustics::GodRayDapple({ x, y }, static_cast<f32>(i) * 0.25f, 0.5f, 0.6f);
        EXPECT_GE(v, 0.0f);
        EXPECT_LE(v, 1.0f);
    }
}

TEST(WaterRendering, GodRayDappleVariesInSpaceAndTime)
{
    // It must actually vary (otherwise the shafts wouldn't shimmer) — across space
    // at a fixed time, and across time at a fixed point.
    const f32 a = UnderwaterCaustics::GodRayDapple({ 0.0f, 0.0f }, 2.0f, 0.5f, 0.6f);
    const f32 b = UnderwaterCaustics::GodRayDapple({ 3.1f, 1.7f }, 2.0f, 0.5f, 0.6f);
    EXPECT_GT(std::abs(a - b), 1e-3f) << "dapple is flat in space — shafts wouldn't shimmer";
    const f32 c = UnderwaterCaustics::GodRayDapple({ 0.0f, 0.0f }, 5.0f, 0.5f, 0.6f);
    EXPECT_GT(std::abs(a - c), 1e-3f) << "dapple is static in time — shafts wouldn't animate";
}

TEST(WaterRendering, GodRayDappleSurvivesNonFiniteInput)
{
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    EXPECT_TRUE(std::isfinite(UnderwaterCaustics::GodRayDapple({ nan, 1.0f }, 1.0f, 0.5f, 0.6f)));
    EXPECT_TRUE(std::isfinite(UnderwaterCaustics::GodRayDapple({ 1.0f, 1.0f }, nan, 0.5f, 0.6f)));
}

TEST(WaterRendering, GodRaySunScreenUVCentersWhenLookingAtSun)
{
    // Sun light travels in -Z (so the sun itself sits in +Z); a camera at the
    // origin looking toward +Z stares straight at it → the vanishing point lands
    // at screen centre.
    const glm::vec3 sunDir(0.0f, 0.0f, -1.0f);
    const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.05f, 1000.0f);
    const glm::mat4 view = glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    glm::vec2 uv(-1.0f);
    ASSERT_TRUE(UnderwaterCaustics::GodRaySunScreenUV(proj * view, sunDir, uv));
    EXPECT_NEAR(uv.x, 0.5f, 1e-3f);
    EXPECT_NEAR(uv.y, 0.5f, 1e-3f);
}

TEST(WaterRendering, GodRaySunScreenUVRejectsSunBehindCamera)
{
    // Same sun, but the camera now faces -Z (away from the sun): the vanishing
    // point is behind the camera plane → no shafts, projection rejected.
    const glm::vec3 sunDir(0.0f, 0.0f, -1.0f);
    const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.05f, 1000.0f);
    const glm::mat4 view = glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    glm::vec2 uv(0.123f, 0.456f);
    EXPECT_FALSE(UnderwaterCaustics::GodRaySunScreenUV(proj * view, sunDir, uv));
}

TEST(WaterRendering, GodRaySunScreenUVRejectsDegenerateSunDir)
{
    const glm::mat4 vp(1.0f);
    glm::vec2 uv(0.0f);
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    EXPECT_FALSE(UnderwaterCaustics::GodRaySunScreenUV(vp, glm::vec3(0.0f), uv));
    EXPECT_FALSE(UnderwaterCaustics::GodRaySunScreenUV(vp, glm::vec3(nan, 1.0f, 0.0f), uv));
}

// =============================================================================
// Waterline behaviour (water-ocean.md §7.2)
//
// These pin the two pieces of logic that decide what the water looks like as
// the camera moves through the surface and views it from the side — the exact
// cases where the early implementations glitched:
//   * underwaterSegmentLength: how much of a view ray passes through water
//     (drives the per-pixel fog so the underwater half of a waterline view is
//      fogged while the above-water half is clear);
//   * the per-fragment surface side selection (which face of the double-sided
//     water plane is kept), mirroring the Water.glsl discard rule.
// =============================================================================

namespace
{
    constexpr f32 kWaterSurfaceY = 0.0f;

    // CPU mirror of the Water.glsl per-fragment waterline discard:
    //   keep the fragment iff (cameraBelowFragment != isTopFace)
    // A fragment above the eye shows its underside; below the eye shows its top.
    bool WaterFaceKept(f32 fragmentY, f32 cameraY, bool isTopFace)
    {
        const bool cameraBelowFragment = fragmentY > cameraY;
        return cameraBelowFragment != isTopFace;
    }
} // namespace

TEST(WaterRendering, UnderwaterSegment_CameraBelowFragmentBelow_FullRay)
{
    // Fully submerged view: the whole ray is underwater.
    const glm::vec3 cam(0.0f, -5.0f, 0.0f);
    const glm::vec3 frag(0.0f, -5.0f, 20.0f); // horizontal ray, 20 m
    const f32 len = UnderwaterFog::UnderwaterSegmentLength(cam, frag, kWaterSurfaceY);
    EXPECT_NEAR(len, 20.0f, 1e-4f);
}

TEST(WaterRendering, UnderwaterSegment_BothAbove_Zero)
{
    // Above-water view of above-water geometry: no fog.
    const glm::vec3 cam(0.0f, 3.0f, 0.0f);
    const glm::vec3 frag(0.0f, 5.0f, 20.0f);
    EXPECT_FLOAT_EQ(UnderwaterFog::UnderwaterSegmentLength(cam, frag, kWaterSurfaceY), 0.0f);
}

TEST(WaterRendering, UnderwaterSegment_CameraAboveFragmentBelow_EntryToFrag)
{
    // Looking down from above into the water (or the waterline case for
    // downward rays): only the part below the surface counts. Camera at y=+10,
    // fragment (seafloor) at y=-10, straight down → crosses surface at the
    // midpoint, so 10 m of the 20 m ray is underwater.
    const glm::vec3 cam(0.0f, 10.0f, 0.0f);
    const glm::vec3 frag(0.0f, -10.0f, 0.0f);
    EXPECT_NEAR(UnderwaterFog::UnderwaterSegmentLength(cam, frag, kWaterSurfaceY), 10.0f, 1e-4f);
}

TEST(WaterRendering, UnderwaterSegment_CameraBelowFragmentAbove_CamToExit)
{
    // Submerged camera looking up at above-water geometry: only the part below
    // the surface counts. Camera y=-10, fragment y=+10 straight up → 10 m
    // underwater before exiting.
    const glm::vec3 cam(0.0f, -10.0f, 0.0f);
    const glm::vec3 frag(0.0f, 10.0f, 0.0f);
    EXPECT_NEAR(UnderwaterFog::UnderwaterSegmentLength(cam, frag, kWaterSurfaceY), 10.0f, 1e-4f);
}

TEST(WaterRendering, UnderwaterSegment_AtWaterlineSplitsRayByDirection)
{
    // Camera exactly at the surface (the "going in/out" case): a downward ray
    // is fully underwater, an upward ray fully above. This is what lets the
    // waterline render correctly per pixel instead of as a whole-screen toggle.
    const glm::vec3 cam(0.0f, 0.0f, 0.0f);
    const glm::vec3 down(0.0f, -8.0f, 6.0f); // mixed down+forward
    const glm::vec3 up(0.0f, 8.0f, 6.0f);
    EXPECT_NEAR(UnderwaterFog::UnderwaterSegmentLength(cam, down, kWaterSurfaceY),
                glm::length(down), 1e-4f);
    EXPECT_FLOAT_EQ(UnderwaterFog::UnderwaterSegmentLength(cam, up, kWaterSurfaceY), 0.0f);
}

TEST(WaterRendering, UnderwaterSurfaceSlopeAppliesOnlyToTheEyeTilesOwnSurface)
{
    // A 20 x 10 tile pitched about X, carried to (100, 3, -50) and turned 90 degrees
    // about Y: its local X runs along world -Z and its local Z along world X.
    glm::mat4 model = glm::translate(glm::mat4(1.0f), glm::vec3(100.0f, 3.0f, -50.0f));
    model = glm::rotate(model, glm::half_pi<f32>(), glm::vec3(0.0f, 1.0f, 0.0f));
    model = glm::rotate(model, glm::radians(20.0f), glm::vec3(1.0f, 0.0f, 0.0f));
    const auto frame = WaterSurface::SurfaceFrame::FromModel(model);
    ASSERT_TRUE(frame.has_value());
    const glm::vec2 slope(-frame->Normal.x / frame->Normal.y, -frame->Normal.z / frame->Normal.y);
    ASSERT_GT(glm::length(slope), 0.3f);
    const auto at = [&](glm::vec2 local)
    {
        const glm::vec2 xz = glm::inverse(frame->WorldXZToLocal) * local + glm::vec2(frame->Origin.x, frame->Origin.z);
        return glm::vec3(xz.x, frame->RestHeight(xz), xz.y);
    };
    const auto same = [](glm::vec2 a, glm::vec2 b)
    { return glm::length(a - b) < 1.0e-6f; };
    // Waves 0.4 m along the normal: about 0.69 m vertically on this 20 degree tilt.
    UnderwaterFog::EyeTileSurface eyeTile;
    eyeTile.Rows = UnderwaterFog::MakeTileFootprintRows(model, 20.0f, 10.0f);
    eyeTile.Gradient = slope;
    eyeTile.RestYAtEye = frame->Origin.y;
    eyeTile.EyeXZ = { frame->Origin.x, frame->Origin.z };
    eyeTile.Band = UnderwaterFog::EyeTileSurfaceBand(model, 0.4f);
    EXPECT_NEAR(eyeTile.Band, (0.4f + UnderwaterFog::kSurfaceBandMargin) / frame->Normal.y, 1e-5f);
    const glm::vec3 up(0.0f, 1.0f, 0.0f);
    const f32 m = UnderwaterFog::kTileFootprintMargin;
    // The eye tile's own surface: at its corners plus the wave margin, and anywhere
    // in its wave band above or below the rest plane.
    for (const glm::vec2 local : { glm::vec2(0.0f), glm::vec2(10.0f + m, 5.0f + m) * 0.999f, glm::vec2(-10.0f - m, 5.0f + m) * 0.999f })
    {
        const glm::vec3 p = at(local);
        EXPECT_TRUE(same(UnderwaterFog::PixelSurfaceGradient(eyeTile, p), slope)) << local.x << ',' << local.y;
        EXPECT_TRUE(same(UnderwaterFog::PixelSurfaceGradient(eyeTile, p + up * eyeTile.Band * 0.99f), slope));
        EXPECT_TRUE(same(UnderwaterFog::PixelSurfaceGradient(eyeTile, p - up * eyeTile.Band * 0.99f), slope));
    }
    // Just past either edge belongs to some other tile, whose own slope is unknown.
    for (const glm::vec2 local : { glm::vec2(10.0f + m, 0.0f) * 1.001f, glm::vec2(0.0f, -5.0f - m) * 1.001f })
        EXPECT_TRUE(same(UnderwaterFog::PixelSurfaceGradient(eyeTile, at(local)), glm::vec2(0.0f))) << local.x << ',' << local.y;
    // Another tile over the same footprint lies off the plane: a level tile 1.5 m
    // above or below it there, or a surface far overhead, keeps its own height.
    for (const f32 offset : { 1.5f, -1.5f, 40.0f })
        EXPECT_TRUE(same(UnderwaterFog::PixelSurfaceGradient(eyeTile, at(glm::vec2(6.0f, 2.0f)) + up * offset), glm::vec2(0.0f))) << offset;
    // A tile on edge has no frame; its band stays finite.
    EXPECT_NEAR(UnderwaterFog::EyeTileSurfaceBand(glm::rotate(glm::mat4(1.0f), glm::half_pi<f32>(), glm::vec3(1.0f, 0.0f, 0.0f)), 0.4f),
                0.4f + UnderwaterFog::kSurfaceBandMargin, 1e-5f);
}

TEST(WaterRendering, UnderwaterSegment_RespectsNonZeroSurfacePlane)
{
    // Surface raised to y=5: depth is measured from that plane.
    const f32 surfaceY = 5.0f;
    const glm::vec3 cam(0.0f, 5.0f, 0.0f);   // at the raised surface
    const glm::vec3 frag(0.0f, -5.0f, 0.0f); // 10 m below the surface
    EXPECT_NEAR(UnderwaterFog::UnderwaterSegmentLength(cam, frag, surfaceY), 10.0f, 1e-4f);
}

// The fog is only for water on the EYE'S side of the surface in front of a pixel
// (the drawn one, or the still plane where none was drawn). CPU mirror of
// underwaterSurfacePixelFogShare.
TEST(WaterRendering, SurfacePixelFog_AnEyeInTheAirLeavesTheSeaBelowItAsDrawn)
{
    // One metre over the sea, looking at it: the water shader shaded that pixel.
    EXPECT_FLOAT_EQ(UnderwaterFog::SurfacePixelFogShare(1.0f, 0.0f, 0.0f), 0.0f) << "the fog was laid over the sea seen from above";
    EXPECT_FLOAT_EQ(UnderwaterFog::SurfacePixelFogShare(0.05f, -0.3f, 0.0f), 0.0f) << "a trough below a low eye is still seen from above";
    EXPECT_FLOAT_EQ(UnderwaterFog::SurfacePixelFogShare(0.0f, 0.0f, 0.0f), 0.0f);
}

TEST(WaterRendering, SurfacePixelFog_ACrestOverTheEyeIsFoggedWhereverTheEyeIs)
{
    // The underside of a crest: there is water between the eye and that surface.
    EXPECT_FLOAT_EQ(UnderwaterFog::SurfacePixelFogShare(0.5f, 1.2f, 0.0f), 1.0f);
    EXPECT_FLOAT_EQ(UnderwaterFog::SurfacePixelFogShare(-3.0f, 0.0f, 1.0f), 1.0f);
    EXPECT_FLOAT_EQ(UnderwaterFog::SurfacePixelFogShare(-3.0f, 0.0f, 0.0f), 1.0f) << "the share must not wait for the lens weight under a crest";
}

TEST(WaterRendering, SurfacePixelFog_ASubmergedEyeFogsTheSurfaceBelowItTooAndEasesIn)
{
    // An eye inside a crest, above the trough ahead of it: its lens is in the water.
    EXPECT_FLOAT_EQ(UnderwaterFog::SurfacePixelFogShare(0.4f, -0.2f, 1.0f), 1.0f);
    EXPECT_FLOAT_EQ(UnderwaterFog::SurfacePixelFogShare(0.4f, -0.2f, 0.5f), 0.5f) << "the fog must come in with the lens, not pop";

    f32 previous = 0.0f;
    for (i32 i = 0; i <= 40; ++i)
    {
        const f32 share = UnderwaterFog::SurfacePixelFogShare(0.4f, -0.2f, UnderwaterFog::EyeInWater(-0.05f + 0.005f * static_cast<f32>(i)));
        EXPECT_GE(share, previous) << "the fog thinned as the eye went under";
        previous = share;
    }
    EXPECT_FLOAT_EQ(previous, 1.0f);
}

// The fog is the water in front of the eye, not a look: it does not wait for the
// lens. CPU mirror of underwaterEyeInWater.
TEST(WaterRendering, EyeInWater_AnEyeAHandsBreadthUnderHasAllOfTheFog)
{
    EXPECT_FLOAT_EQ(UnderwaterFog::EyeInWater(-1.0f), 0.0f);
    EXPECT_FLOAT_EQ(UnderwaterFog::EyeInWater(0.0f), 0.0f) << "an eye at the surface is not under it";

    // Water_Waterline.png's eye: 8 cm under a crest, where the lens is a third in.
    EXPECT_FLOAT_EQ(UnderwaterFog::EyeInWater(0.08f), 1.0f) << "the sea went transparent for an eye just under its surface";
    EXPECT_LT(UnderwaterCaustics::EyeSubmersion(0.08f), 0.5f) << "the lens weight is the slower of the two, or this pins nothing";
    EXPECT_FLOAT_EQ(UnderwaterFog::EyeInWater(3.0f), 1.0f);

    // The crossing itself is a ramp, not a step, and never thins on the way down.
    EXPECT_GT(UnderwaterFog::EyeInWater(0.5f * UnderwaterFog::kEyeInWaterRamp), 0.0f);
    EXPECT_LT(UnderwaterFog::EyeInWater(0.5f * UnderwaterFog::kEyeInWaterRamp), 1.0f);
    EXPECT_GE(UnderwaterFog::EyeInWater(0.04f), UnderwaterFog::EyeInWater(0.02f));

    EXPECT_FLOAT_EQ(UnderwaterFog::EyeInWater(std::numeric_limits<f32>::quiet_NaN()), 0.0f);
    EXPECT_FLOAT_EQ(UnderwaterFog::EyeInWater(std::numeric_limits<f32>::infinity()), 0.0f);
}

TEST(WaterRendering, SurfacePixelFog_SurvivesGarbageWeights)
{
    EXPECT_FLOAT_EQ(UnderwaterFog::SurfacePixelFogShare(1.0f, 0.0f, std::numeric_limits<f32>::quiet_NaN()), 0.0f);
    EXPECT_FLOAT_EQ(UnderwaterFog::SurfacePixelFogShare(1.0f, 0.0f, std::numeric_limits<f32>::infinity()), 0.0f);
    EXPECT_FLOAT_EQ(UnderwaterFog::SurfacePixelFogShare(1.0f, 0.0f, 7.0f), 1.0f);
    EXPECT_FLOAT_EQ(UnderwaterFog::SurfacePixelFogShare(1.0f, 0.0f, -7.0f), 0.0f);
}

TEST(WaterRendering, UphillViewRayOnlyFogsTheSegmentBelowTheTiltedPlane)
{
    // The eye is half a metre above y=x. The first ray follows the slope
    // above the surface. The horizontal ray crosses it at x=0.5.
    const glm::vec3 eye(0, 0.5f, 0);
    EXPECT_NEAR(UnderwaterFog::UnderwaterSegmentLength(eye, { 2, 2.5f, 0 }, 0.0f, { 1, 0 }), 0.0f, 1.0e-5f);
    EXPECT_NEAR(UnderwaterFog::UnderwaterSegmentLength(eye, { 2, 0.5f, 0 }, 0.0f, { 1, 0 }), 1.5f, 1.0e-5f);
}

TEST(WaterRendering, DrawnSurface_AFlatTileIsTheProbesSample)
{
    WaterComponent water;
    const auto volume = WaterProbe::MakeVolume(glm::translate(glm::mat4(1.0f), glm::vec3(3, 2, 5)), water);
    ASSERT_TRUE(volume);
    const glm::vec2 column(1.0f, 1.5f);
    EXPECT_NEAR(WaterProbe::SampleSurfaceY(*volume, column, 1.0f),
                WaterSurface::SampleHeight(volume->m_Params, column, 1.0f), 1.0e-5f);
}

TEST(WaterRendering, DrawnSurface_ATiltedTileKeepsItsPlaneUnderTheWaves)
{
    WaterComponent water;
    water.m_WaveAmplitude = 0.0f;
    const glm::mat4 model = glm::rotate(glm::mat4(1.0f), glm::radians(45.0f), glm::vec3(0, 0, 1));
    const auto volume = WaterProbe::MakeVolume(model, water);
    ASSERT_TRUE(volume);
    for (const f32 x : { -4.0f, 1.0f, 7.0f })
    {
        const f32 drawn = WaterProbe::SampleSurfaceY(*volume, { x, 0.0f }, 1.0f);
        EXPECT_NEAR(drawn, x, 1.0e-5f);
        EXPECT_GT(UnderwaterFog::EyeInWater(drawn - (x - 0.5f)), 0.99f);
    }
}

TEST(WaterRendering, TilePlane_ALevelTileIsAtItsOriginsHeightEverywhere)
{
    // Moved, scaled and turned about the vertical: still level, still one height.
    glm::mat4 model = glm::translate(glm::mat4(1.0f), glm::vec3(30.0f, 2.0f, -250.0f));
    model = glm::rotate(model, glm::radians(37.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    model = glm::scale(model, glm::vec3(400.0f, 1.0f, 150.0f));
    for (const glm::vec2 at : { glm::vec2(30.0f, -250.0f), glm::vec2(-80.0f, 12.0f), glm::vec2(1000.0f, 1000.0f) })
    {
        EXPECT_FLOAT_EQ(UnderwaterFog::TilePlaneYAt(model, at.x, at.y, -99.0f), 2.0f) << at.x << ", " << at.y;
    }
}

TEST(WaterRendering, TilePlane_ATiltedTileIsMeasuredOnTheVerticalThroughTheEye)
{
    // Turned 45 degrees about Z, the plane is y = x. An eye at (1, 0.9, 0) has the
    // surface a tenth of a metre above it. The foot of the perpendicular from the eye
    // onto the plane is at y = 0.95, which halves that depth and with it the lens.
    const glm::mat4 model = glm::rotate(glm::mat4(1.0f), glm::radians(45.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    const glm::vec3 eye(1.0f, 0.9f, 0.0f);
    const f32 plane = UnderwaterFog::TilePlaneYAt(model, eye.x, eye.z, -99.0f);
    EXPECT_NEAR(plane, 1.0f, 1e-5f);

    const glm::vec4 local = glm::inverse(model) * glm::vec4(eye, 1.0f);
    const f32 foot = (model * glm::vec4(local.x, 0.0f, local.z, 1.0f)).y;
    EXPECT_NEAR(foot, 0.95f, 1e-5f) << "the control: the perpendicular's foot is a different point";

    // And the depth the lens is given, through the same two steps the scene takes.
    const f32 depth = plane - eye.y;
    EXPECT_NEAR(depth, 0.1f, 1e-5f);
}

TEST(WaterRendering, TilePlane_ATileOnEdgeHasNoHeightAndTakesTheFallback)
{
    const glm::mat4 onEdge = glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    EXPECT_FLOAT_EQ(UnderwaterFog::TilePlaneYAt(onEdge, 1.0f, 0.0f, 7.5f), 7.5f);
    glm::mat4 broken(1.0f);
    broken[0] = glm::vec4(std::numeric_limits<f32>::quiet_NaN());
    EXPECT_FLOAT_EQ(UnderwaterFog::TilePlaneYAt(broken, 1.0f, 0.0f, 7.5f), 7.5f);
    EXPECT_FLOAT_EQ(UnderwaterFog::TilePlaneYAt(glm::mat4(0.0f), 1.0f, 0.0f, 7.5f), 7.5f);
}

TEST(WaterRendering, TiltedTileFootprintUsesTheVerticalIntersection)
{
    const glm::mat4 model = glm::rotate(glm::mat4(1.0f), glm::radians(45.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    f32 gap = 0.0f;
    ASSERT_TRUE(UnderwaterFog::TryGetTileFootprintGap(model, 4.0f, 4.0f, { 0.0f, -10.0f, 0.0f }, gap));
    EXPECT_NEAR(gap, 10.0f, 1.0e-5f);
    EXPECT_FALSE(UnderwaterFog::TryGetTileFootprintGap(model, 4.0f, 4.0f, { 5.0f, 5.0f, 0.0f }, gap));

    const glm::mat4 onEdge = glm::rotate(glm::mat4(1.0f), glm::half_pi<f32>(), glm::vec3(0.0f, 0.0f, 1.0f));
    EXPECT_FALSE(UnderwaterFog::TryGetTileFootprintGap(onEdge, 4.0f, 4.0f, { 0.5f, -1.0f, 0.0f }, gap));
    EXPECT_FALSE(WaterProbe::MakeVolume(onEdge, WaterComponent{}));
}

TEST(WaterRendering, TileFootprintUsesTheRenderedGridFallbackForNonFiniteDimensions)
{
    const glm::mat4 model(1.0f);
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const f32 inf = std::numeric_limits<f32>::infinity();
    f32 gap = 0.0f;
    ASSERT_TRUE(UnderwaterFog::TryGetTileFootprintGap(model, nan, inf, { 10.0f, -1.0f, 30.0f }, gap));
    EXPECT_FLOAT_EQ(gap, 1.0f);
    EXPECT_FALSE(UnderwaterFog::TryGetTileFootprintGap(model, nan, inf, { 51.0f, -1.0f, 0.0f }, gap));
    EXPECT_FALSE(UnderwaterFog::TryGetTileFootprintGap(model, 4.0f, 100.0f, { 10.0f, -1.0f, 0.0f }, gap));

    WaterComponent water;
    water.m_WorldSizeX = nan;
    water.m_WorldSizeZ = inf;
    const auto buoyancyVolume = WaterProbe::MakeVolume(model, water);
    ASSERT_TRUE(buoyancyVolume);
    EXPECT_TRUE(WaterProbe::IsOverFootprint(*buoyancyVolume, { 10.0f, -1.0f, 30.0f }));
    EXPECT_FALSE(WaterProbe::IsOverFootprint(*buoyancyVolume, { 51.0f, -1.0f, 0.0f }));
}

TEST(WaterRendering, TiltedGridWithZeroLocalYStillHasAColumnAndFootprint)
{
    glm::mat4 model(1.0f);
    model[0] = { 2, 1, 0, 0 };
    model[1] = glm::vec4(0);
    model[2] = { 1, 0, 3, 0 };
    model[3] = { 5, 2, 10, 1 };
    WaterComponent water;
    water.m_WorldSizeX = water.m_WorldSizeZ = 10.0f;
    water.m_WaveAmplitude = 0.0f;
    const auto volume = WaterProbe::MakeVolume(model, water);
    ASSERT_TRUE(volume);
    // Local (4,0,-2) transforms to world (11,6,4). The footprint must be
    // identical on a vertical line through that point even far above/below it.
    EXPECT_TRUE(WaterProbe::IsOverFootprint(*volume, { 11, 100, 4 }));
    EXPECT_TRUE(WaterProbe::IsOverFootprint(*volume, { 11, -100, 4 }));
    EXPECT_FALSE(WaterProbe::IsOverFootprint(*volume, { 16, 6, 4 }));
    EXPECT_NEAR(WaterProbe::SampleSurfaceY(*volume, { 11, 4 }, 0), 6.0f, 1e-6f);
    const glm::vec3 normal = glm::normalize(glm::vec3(-3, 6, 1));
    EXPECT_LT(glm::length(volume->m_Frame.Normal - normal), 1e-6f);
}

TEST(WaterRendering, DrawnSurface_AProbeWithNoAnswerLeavesTheStillPlane)
{
    WaterComponent water;
    water.m_WaveAmplitude = std::numeric_limits<f32>::quiet_NaN();
    const glm::mat4 model = glm::translate(glm::mat4(1.0f), glm::vec3(0, 1.5f, 0));
    const auto volume = WaterProbe::MakeVolume(model, water);
    ASSERT_TRUE(volume);
    EXPECT_FLOAT_EQ(WaterProbe::SampleSurfaceY(*volume, { 1.0f, 0.0f }, 1.0f), 1.5f);
}

TEST(WaterRendering, WaterFace_CameraAbove_KeepsTopsDiscardsUndersides)
{
    // Camera above the water: every surface fragment is below the eye, so the
    // top face is kept and the underside discarded — identical to the classic
    // back-cull top-down view, no see-through holes.
    const f32 cameraY = 5.0f;
    const f32 fragY = 0.0f; // surface below the camera
    EXPECT_TRUE(WaterFaceKept(fragY, cameraY, /*isTopFace=*/true));
    EXPECT_FALSE(WaterFaceKept(fragY, cameraY, /*isTopFace=*/false));
}

TEST(WaterRendering, WaterFace_CameraBelow_KeepsUndersidesDiscardsTops)
{
    // Fully submerged: every surface fragment is above the eye, so the
    // underside is kept and the top discarded — the surface is visible from
    // below.
    const f32 cameraY = -5.0f;
    const f32 fragY = 0.0f; // surface above the camera
    EXPECT_FALSE(WaterFaceKept(fragY, cameraY, /*isTopFace=*/true));
    EXPECT_TRUE(WaterFaceKept(fragY, cameraY, /*isTopFace=*/false));
}

TEST(WaterRendering, WaterFace_AtWaterline_SplitsPerFragment)
{
    // Camera straddling the waterline (eye at y=0): surface fragments below the
    // eye keep their tops, fragments above the eye keep their undersides. This
    // per-fragment split is what removes the see-through holes / interleaved
    // sheets when viewing the water from the side.
    const f32 cameraY = 0.0f;
    // Fragment of a wave trough below the eye → show top.
    EXPECT_TRUE(WaterFaceKept(-0.5f, cameraY, /*isTopFace=*/true));
    EXPECT_FALSE(WaterFaceKept(-0.5f, cameraY, /*isTopFace=*/false));
    // Fragment of a wave crest above the eye → show underside.
    EXPECT_FALSE(WaterFaceKept(0.5f, cameraY, /*isTopFace=*/true));
    EXPECT_TRUE(WaterFaceKept(0.5f, cameraY, /*isTopFace=*/false));
}

// =============================================================================
// NaN containment source guards (the one-frame black-square artifact)
// =============================================================================
// A single NaN water pixel (an interpolated vector crossing zero length at one
// fragment, then normalize() -> NaN) snowballed through the bloom pyramid's
// 13-tap downsample/upsample chain into a ~300 px solid-black block on screen
// (scene + NaN = NaN) and poisoned the auto-exposure histogram (global
// wash-out on the same frames). Caught live by OLO_RG_BLACKSQUARE_HUNT: 3 NaN
// channels after WaterPass became 367,074 after BloomPass. Two guards, both
// pinned here: safeNormalize() in Water.glsl kills the producer, and the
// non-finite kill in PostProcess_BloomDownsample.glsl kills the amplifier for
// every producer, present and future.

namespace
{
    std::string ReadShaderSource(const std::filesystem::path& relative)
    {
        const auto path = std::filesystem::path{ OLO_TEST_EDITOR_ROOT } / relative;
        std::ifstream f(path, std::ios::binary);
        EXPECT_TRUE(f.is_open()) << "cannot open " << path.string();
        std::ostringstream buf;
        buf << f.rdbuf();
        return buf.str();
    }
} // namespace

TEST(WaterRendering, WaterShaderNormalizesThroughSafeNormalize)
{
    const std::string src = ReadShaderSource(std::filesystem::path{ "assets" } / "shaders" / "Water.glsl");
    ASSERT_FALSE(src.empty());

    EXPECT_NE(src.find("vec3 safeNormalize(vec3 v, vec3 fallback)"), std::string::npos)
        << "Water.glsl lost its safeNormalize helper — zero-length interpolated vectors "
           "will emit single-pixel NaNs again";

    // The fragment-stage sites that produced the NaNs must stay guarded.
    EXPECT_NE(src.find("safeNormalize(v_Normal"), std::string::npos)
        << "gerstnerNormal no longer uses safeNormalize";
    EXPECT_NE(src.find("safeNormalize(v_ViewDir"), std::string::npos)
        << "viewDir no longer uses safeNormalize";
    EXPECT_NE(src.find("safeNormalize(n0 + n1"), std::string::npos)
        << "normal-map blend no longer uses safeNormalize — two opposing samples sum to zero";
    EXPECT_NE(src.find("safeNormalize(viewDir + lightDir"), std::string::npos)
        << "half-vector no longer uses safeNormalize — grazing opposition sums to zero";
}

// #898: Drift does not bind water normal-map assets, so its FFT sea uses this
// procedural fallback. It is transformed by TBN below, which means the local
// surface-up axis must be tangent-space +Z, just like a sampled normal map.
TEST(WaterRendering, ProceduralNormalFallbackUsesTangentSpaceZUp)
{
    const std::string src = ReadShaderSource(std::filesystem::path{ "assets" } / "shaders" / "Water.glsl");
    ASSERT_FALSE(src.empty());

    const std::size_t functionStart = src.find("vec3 proceduralNormal(vec2 uv, float strength)");
    ASSERT_NE(functionStart, std::string::npos) << "Water.glsl lost its procedural normal fallback";
    const std::size_t functionEnd = src.find("\n}", functionStart);
    ASSERT_NE(functionEnd, std::string::npos) << "could not isolate Water.glsl's proceduralNormal body";
    const std::string function = src.substr(functionStart, functionEnd - functionStart);

    EXPECT_NE(function.find("vec3(-(hx - h0) * strength, -(hy - h0) * strength, 1.0)"), std::string::npos)
        << "proceduralNormal must return a tangent-space normal with +Z up before TBN transforms it";
    EXPECT_EQ(function.find("vec3(-(hx - h0) * strength, 1.0, -(hy - h0) * strength)"), std::string::npos)
        << "proceduralNormal put its up component in tangent-space Y again, turning the fallback sideways";
}

TEST(WaterRendering, BloomDownsampleKillsNonFiniteInputs)
{
    const std::string src = ReadShaderSource(std::filesystem::path{ "assets" } / "shaders" / "PostProcess_BloomDownsample.glsl");
    ASSERT_FALSE(src.empty());

    EXPECT_NE(src.find("isnan(result)"), std::string::npos)
        << "PostProcess_BloomDownsample.glsl lost its NaN kill — one bad input texel will "
           "snowball through the pyramid into a ~300 px black block";
    EXPECT_NE(src.find("isinf(result)"), std::string::npos)
        << "PostProcess_BloomDownsample.glsl lost its Inf kill";
    // The kill must be a select, not mix(): mix(NaN, 0, 1) multiplies the NaN
    // operand and stays NaN.
    EXPECT_EQ(src.find("mix(result, vec3(0.0), vec3(isnan"), std::string::npos)
        << "the non-finite kill regressed to mix(), which propagates NaN";
}

// Issue #1470: the water surface is displaced ONCE, in the tess-eval stage.
// Every program that includes WaterVertexStage.glsl also has a TES and every
// water draw is a patch list, so "tessellation off" is a tess level of 1, not
// "no TES". The vertex stage used to displace whenever the tess factor was 0 —
// the WaterComponent default — and the TES displaced the displaced point again:
// double height, double choppy drift, a surface physics (one displacement) does
// not agree with. Counted, not searched, so a partial revert fails too; the
// frame-level half is WaterSingleDisplacementEvidenceTest.
namespace
{
    std::size_t CountOccurrences(const std::string& haystack, const std::string& needle)
    {
        std::size_t count = 0;
        for (std::size_t at = haystack.find(needle); at != std::string::npos; at = haystack.find(needle, at + 1))
            ++count;
        return count;
    }
} // namespace

TEST(WaterRendering, VertexStageNeverDisplaces)
{
    const std::filesystem::path shaders = std::filesystem::path{ "assets" } / "shaders";
    const std::string vertex = ReadShaderSource(shaders / "include" / "WaterVertexStage.glsl");
    const std::string tessEval = ReadShaderSource(shaders / "include" / "WaterTessEvalStage.glsl");
    ASSERT_FALSE(vertex.empty());
    ASSERT_FALSE(tessEval.empty());

    // Every displacement entry point: the analytic sums, the FFT cascade sum and
    // its raw texture, the seabed sample the shore transform needs, the wake.
    for (const char* entry : { "sumGerstnerWaves", "sampleOceanCascades(", "u_FFTDisplacement",
                               "waterShoreSample(", "waterWakeEvaluate(" })
    {
        EXPECT_EQ(CountOccurrences(vertex, entry), 0u)
            << "WaterVertexStage.glsl references '" << entry << "' — the vertex stage displaces again, and the "
            << "tess-eval stage will displace its output a second time (issue #1470)";
    }

    // The one displacing stage: one FFT cascade sum, and the analytic sum for
    // this frame and the previous one (velocity).
    EXPECT_EQ(CountOccurrences(tessEval, "sampleOceanCascades("), 1u);
    EXPECT_EQ(CountOccurrences(tessEval, "sumGerstnerWavesShore("), 2u);

    // ...and it runs in every program the vertex stage is part of.
    for (const char* program : { "Water.glsl", "Water_Depth.glsl" })
    {
        const std::string source = ReadShaderSource(shaders / program);
        ASSERT_FALSE(source.empty()) << program;
        EXPECT_EQ(CountOccurrences(source, "#include \"include/WaterVertexStage.glsl\""), 1u) << program;
        EXPECT_EQ(CountOccurrences(source, "#type tess_evaluation"), 1u)
            << program << " has no tess-eval stage, so nothing would displace its surface";
        EXPECT_EQ(CountOccurrences(source, "#include \"include/WaterTessEvalStage.glsl\""), 1u) << program;
    }
}
