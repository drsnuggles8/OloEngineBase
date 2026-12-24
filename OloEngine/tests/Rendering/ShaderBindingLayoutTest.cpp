#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "OloEngine/Renderer/ShaderBindingLayout.h"

#include <set>
#include <string>

using namespace OloEngine; // NOLINT(google-build-using-namespace) — test file, brevity preferred

// =============================================================================
// UBO Size Alignment — std140 requires 16-byte alignment
// =============================================================================

TEST(ShaderBindingLayout, CameraUBOAlignment)
{
    EXPECT_EQ(sizeof(UBOStructures::CameraUBO) % 16, 0u)
        << "CameraUBO must be 16-byte aligned for std140";
}

TEST(ShaderBindingLayout, PBRMaterialUBOAlignment)
{
    EXPECT_EQ(sizeof(UBOStructures::PBRMaterialUBO) % 16, 0u)
        << "PBRMaterialUBO must be 16-byte aligned for std140";
}

TEST(ShaderBindingLayout, ModelUBOAlignment)
{
    EXPECT_EQ(sizeof(UBOStructures::ModelUBO) % 16, 0u)
        << "ModelUBO must be 16-byte aligned for std140";
}

TEST(ShaderBindingLayout, AnimationUBOAlignment)
{
    EXPECT_EQ(sizeof(UBOStructures::AnimationUBO) % 16, 0u)
        << "AnimationUBO must be 16-byte aligned for std140";
}

TEST(ShaderBindingLayout, MultiLightUBOAlignment)
{
    EXPECT_EQ(sizeof(UBOStructures::MultiLightUBO) % 16, 0u)
        << "MultiLightUBO must be 16-byte aligned for std140";
}

TEST(ShaderBindingLayout, ShadowUBOAlignment)
{
    EXPECT_EQ(sizeof(UBOStructures::ShadowUBO) % 16, 0u)
        << "ShadowUBO must be 16-byte aligned for std140";
}

TEST(ShaderBindingLayout, TerrainUBOAlignment)
{
    EXPECT_EQ(sizeof(UBOStructures::TerrainUBO) % 16, 0u)
        << "TerrainUBO must be 16-byte aligned for std140";
}

TEST(ShaderBindingLayout, BrushPreviewUBOAlignment)
{
    EXPECT_EQ(sizeof(UBOStructures::BrushPreviewUBO) % 16, 0u)
        << "BrushPreviewUBO must be 16-byte aligned for std140";
}

TEST(ShaderBindingLayout, FoliageUBOAlignment)
{
    EXPECT_EQ(sizeof(UBOStructures::FoliageUBO) % 16, 0u)
        << "FoliageUBO must be 16-byte aligned for std140";
}

TEST(ShaderBindingLayout, DecalUBOAlignment)
{
    EXPECT_EQ(sizeof(UBOStructures::DecalUBO) % 16, 0u)
        << "DecalUBO must be 16-byte aligned for std140";
}

TEST(ShaderBindingLayout, IBLParametersUBOAlignment)
{
    EXPECT_EQ(sizeof(UBOStructures::IBLParametersUBO) % 16, 0u)
        << "IBLParametersUBO must be 16-byte aligned for std140";
}

// =============================================================================
// UBO Size Stability — Known expected sizes (if they change, shader layouts break)
// =============================================================================

TEST(ShaderBindingLayout, TerrainUBOSizeStable)
{
    // 144 before issue #715 appended the three virtual-texture vec4s (-> 192);
    // slice 3 appended VTParams3 plus the 64-sector x 2-vec4 adaptive table
    // (-> 2256); issue #1336 appended the ambient-ladder controls vec4
    // (-> 2272); issue #1721 appended the two-scale layer sampling vec4 and
    // the macro-map vec4 (-> 2304). The GLSL side is include/TerrainParamsBlock.glsl — ONE
    // declaration shared by all eight terrain shaders, so bumping this number
    // and forgetting the shader is a single-file fix rather than the
    // thirteen-copy hunt it used to be.
    EXPECT_EQ(offsetof(UBOStructures::TerrainUBO, PatchMorph), 2304u);
    EXPECT_EQ(sizeof(UBOStructures::TerrainUBO), 2320u);
}

TEST(ShaderBindingLayout, BrushPreviewUBOSizeStable)
{
    EXPECT_EQ(sizeof(UBOStructures::BrushPreviewUBO), 32u);
}

TEST(ShaderBindingLayout, FoliageUBOSizeStable)
{
    // 48 base bytes + 2 vec4 octahedral impostor params (issue #433) = 80,
    // + MeshParams and MeshViewPos for the authored plant mesh (#1233) = 112,
    // + the four leaf-material vec4s (#1234) = 176,
    // + six wind/history snapshot vec4s (#1236) = 272, + the two LOD transition
    // lanes (#1237) = 304, + the interaction params lane and its 16-slot
    // influence array (#1238) = 1344, - the legacy wind clock vec4 (#1502) = 1328,
    // + the three tree-snow vec4s (#2165) = 1376, + the impostor anchor (16) = 1392,
    // + the near-to-middle hand-over band (#2093) = 1408.
    // Every foliage shader declares the block WHOLE, including the vec4s it
    // does not read, so a field appended for one of them cannot land at a
    // different offset in another.
    EXPECT_EQ(sizeof(UBOStructures::FoliageUBO), 1408u);
}

TEST(ShaderBindingLayout, DecalUBOSizeStable)
{
    EXPECT_EQ(sizeof(UBOStructures::DecalUBO), 176u);
}

// =============================================================================
// Binding Slot Uniqueness — No Two UBO Types Share the Same Slot
// =============================================================================

TEST(ShaderBindingLayout, UBOBindingSlotUniqueness)
{
    std::set<u32> usedSlots;

    auto checkSlot = [&usedSlots](u32 slot, const char* name)
    {
        EXPECT_EQ(usedSlots.count(slot), 0u)
            << "UBO binding slot " << slot << " (" << name << ") is already in use!";
        usedSlots.insert(slot);
    };

    checkSlot(ShaderBindingLayout::UBO_CAMERA, "UBO_CAMERA");
    // Binding 1 (formerly UBO_LIGHTS / single-light LightProperties) is now free.
    checkSlot(ShaderBindingLayout::UBO_MATERIAL, "UBO_MATERIAL");
    checkSlot(ShaderBindingLayout::UBO_PARTICLE_MESH_INSTANCE, "UBO_PARTICLE_MESH_INSTANCE");
    checkSlot(ShaderBindingLayout::UBO_ANIMATION, "UBO_ANIMATION");
    checkSlot(ShaderBindingLayout::UBO_MULTI_LIGHTS, "UBO_MULTI_LIGHTS");
    checkSlot(ShaderBindingLayout::UBO_SHADOW, "UBO_SHADOW");
    checkSlot(ShaderBindingLayout::UBO_USER_0, "UBO_USER_0");
    checkSlot(ShaderBindingLayout::UBO_USER_1, "UBO_USER_1");
    checkSlot(ShaderBindingLayout::UBO_SSAO, "UBO_SSAO");
    checkSlot(ShaderBindingLayout::UBO_TERRAIN, "UBO_TERRAIN");
    checkSlot(ShaderBindingLayout::UBO_BRUSH_PREVIEW, "UBO_BRUSH_PREVIEW");
    checkSlot(ShaderBindingLayout::UBO_FOLIAGE, "UBO_FOLIAGE");
    checkSlot(ShaderBindingLayout::UBO_SNOW, "UBO_SNOW");
    checkSlot(ShaderBindingLayout::UBO_SSS, "UBO_SSS");
    checkSlot(ShaderBindingLayout::UBO_WIND, "UBO_WIND");
    checkSlot(ShaderBindingLayout::UBO_SNOW_ACCUMULATION, "UBO_SNOW_ACCUMULATION");
    checkSlot(ShaderBindingLayout::UBO_FOG, "UBO_FOG");
    checkSlot(ShaderBindingLayout::UBO_PRECIPITATION, "UBO_PRECIPITATION");
    checkSlot(ShaderBindingLayout::UBO_PRECIPITATION_SCREEN, "UBO_PRECIPITATION_SCREEN");
    checkSlot(ShaderBindingLayout::UBO_FOG_VOLUMES, "UBO_FOG_VOLUMES");
    checkSlot(ShaderBindingLayout::UBO_DECAL, "UBO_DECAL");
    checkSlot(ShaderBindingLayout::UBO_VIRTUAL_DRAW, "UBO_VIRTUAL_DRAW");
    checkSlot(ShaderBindingLayout::UBO_DEBUG_DRAW, "UBO_DEBUG_DRAW");               // #725
    checkSlot(ShaderBindingLayout::UBO_REFLECTION_PROBES, "UBO_REFLECTION_PROBES"); // #705
}

// =============================================================================
// Texture Slot Uniqueness (engine-defined standard slots)
// =============================================================================

TEST(ShaderBindingLayout, TextureSlotUniqueness)
{
    std::set<u32> usedSlots;

    auto checkSlot = [&usedSlots](u32 slot, const char* name)
    {
        EXPECT_EQ(usedSlots.count(slot), 0u)
            << "Texture slot " << slot << " (" << name << ") is already in use!";
        usedSlots.insert(slot);
    };

    checkSlot(ShaderBindingLayout::TEX_DIFFUSE, "TEX_DIFFUSE");
    checkSlot(ShaderBindingLayout::TEX_SPECULAR, "TEX_SPECULAR");
    checkSlot(ShaderBindingLayout::TEX_NORMAL, "TEX_NORMAL");
    checkSlot(ShaderBindingLayout::TEX_HEIGHT, "TEX_HEIGHT");
    checkSlot(ShaderBindingLayout::TEX_AMBIENT, "TEX_AMBIENT");
    checkSlot(ShaderBindingLayout::TEX_EMISSIVE, "TEX_EMISSIVE");
    checkSlot(ShaderBindingLayout::TEX_ROUGHNESS, "TEX_ROUGHNESS");
    checkSlot(ShaderBindingLayout::TEX_METALLIC, "TEX_METALLIC");
    checkSlot(ShaderBindingLayout::TEX_SHADOW, "TEX_SHADOW");
    checkSlot(ShaderBindingLayout::TEX_ENVIRONMENT, "TEX_ENVIRONMENT");
    // Distance-impostor reflection probe arrays (issue #705).
    checkSlot(ShaderBindingLayout::TEX_REFLECTION_PROBE_RADIANCE, "TEX_REFLECTION_PROBE_RADIANCE");
    checkSlot(ShaderBindingLayout::TEX_REFLECTION_PROBE_DISTANCE, "TEX_REFLECTION_PROBE_DISTANCE");
}

// =============================================================================
// SSBO Slot Uniqueness
// =============================================================================

TEST(ShaderBindingLayout, SSBOSlotUniqueness)
{
    std::set<u32> usedSlots;

    auto checkSlot = [&usedSlots](u32 slot, const char* name)
    {
        EXPECT_EQ(usedSlots.count(slot), 0u)
            << "SSBO slot " << slot << " (" << name << ") is already in use!";
        usedSlots.insert(slot);
    };

    checkSlot(ShaderBindingLayout::SSBO_GPU_PARTICLES, "SSBO_GPU_PARTICLES");
    checkSlot(ShaderBindingLayout::SSBO_ALIVE_INDICES, "SSBO_ALIVE_INDICES");
    checkSlot(ShaderBindingLayout::SSBO_COUNTERS, "SSBO_COUNTERS");
    checkSlot(ShaderBindingLayout::SSBO_FREE_LIST, "SSBO_FREE_LIST");
    checkSlot(ShaderBindingLayout::SSBO_INDIRECT_DRAW, "SSBO_INDIRECT_DRAW");
    checkSlot(ShaderBindingLayout::SSBO_EMIT_STAGING, "SSBO_EMIT_STAGING");
    // SSBO_FOLIAGE_INSTANCES (6) was a reservation nothing claimed; issue
    // #1015 retired it and gave 6 to SSBO_DDGI_PROBE_AUX (checked below).
    checkSlot(ShaderBindingLayout::SSBO_SNOW_DEFORMERS, "SSBO_SNOW_DEFORMERS");
    checkSlot(ShaderBindingLayout::SSBO_FLUID_POSITIONS, "SSBO_FLUID_POSITIONS");
    checkSlot(ShaderBindingLayout::SSBO_FLUID_VELOCITIES, "SSBO_FLUID_VELOCITIES");
    checkSlot(ShaderBindingLayout::SSBO_FLUID_PREDICTED_A, "SSBO_FLUID_PREDICTED_A");
    checkSlot(ShaderBindingLayout::SSBO_FLUID_PREDICTED_B, "SSBO_FLUID_PREDICTED_B");
    checkSlot(ShaderBindingLayout::SSBO_FLUID_AUX, "SSBO_FLUID_AUX");
    checkSlot(ShaderBindingLayout::SSBO_FLUID_GRID_HEAD, "SSBO_FLUID_GRID_HEAD");
    checkSlot(ShaderBindingLayout::SSBO_FLUID_GRID_NEXT, "SSBO_FLUID_GRID_NEXT");
    checkSlot(ShaderBindingLayout::SSBO_FLUID_COUNTERS, "SSBO_FLUID_COUNTERS");
    checkSlot(ShaderBindingLayout::SSBO_FLUID_EMIT_STAGING, "SSBO_FLUID_EMIT_STAGING");
    checkSlot(ShaderBindingLayout::SSBO_FLUID_BODY_PROXIES, "SSBO_FLUID_BODY_PROXIES");
    checkSlot(ShaderBindingLayout::SSBO_FLUID_BODY_IMPULSES, "SSBO_FLUID_BODY_IMPULSES");
    checkSlot(ShaderBindingLayout::SSBO_FLUID_VELOCITIES_ALT, "SSBO_FLUID_VELOCITIES_ALT");
    checkSlot(ShaderBindingLayout::SSBO_VIRTUAL_CLUSTERS, "SSBO_VIRTUAL_CLUSTERS");
    checkSlot(ShaderBindingLayout::SSBO_VIRTUAL_GROUPS, "SSBO_VIRTUAL_GROUPS");
    checkSlot(ShaderBindingLayout::SSBO_VIRTUAL_INSTANCES, "SSBO_VIRTUAL_INSTANCES");
    checkSlot(ShaderBindingLayout::SSBO_VIRTUAL_DRAW_COMMANDS, "SSBO_VIRTUAL_DRAW_COMMANDS");
    checkSlot(ShaderBindingLayout::SSBO_VIRTUAL_DRAW_ARGS, "SSBO_VIRTUAL_DRAW_ARGS");
    checkSlot(ShaderBindingLayout::SSBO_VIRTUAL_VISIBLE, "SSBO_VIRTUAL_VISIBLE");
    checkSlot(ShaderBindingLayout::SSBO_VIRTUAL_VERTICES, "SSBO_VIRTUAL_VERTICES");
    checkSlot(ShaderBindingLayout::SSBO_VIRTUAL_SW_LIST, "SSBO_VIRTUAL_SW_LIST");
    checkSlot(ShaderBindingLayout::SSBO_VIRTUAL_VISBUFFER, "SSBO_VIRTUAL_VISBUFFER");
    checkSlot(ShaderBindingLayout::SSBO_VIRTUAL_INDICES, "SSBO_VIRTUAL_INDICES");
    checkSlot(ShaderBindingLayout::SSBO_VIRTUAL_GROUP_STATES, "SSBO_VIRTUAL_GROUP_STATES");
    checkSlot(ShaderBindingLayout::SSBO_VIRTUAL_REJECTED, "SSBO_VIRTUAL_REJECTED");
    checkSlot(ShaderBindingLayout::SSBO_RESOURCE_HEAP, "SSBO_RESOURCE_HEAP");
    // GPU-pushable shader debug draws (issue #725). Seven consecutive channels;
    // ShaderDebugDraw derives each one's binding as SSBO_DEBUG_DRAW_FIRST +
    // enumerator, so a collision here would silently point two channels at one
    // buffer — the entries of one primitive reinterpreted as another's.
    checkSlot(ShaderBindingLayout::SSBO_DEBUG_DRAW_LINE, "SSBO_DEBUG_DRAW_LINE");
    checkSlot(ShaderBindingLayout::SSBO_DEBUG_DRAW_CIRCLE, "SSBO_DEBUG_DRAW_CIRCLE");
    checkSlot(ShaderBindingLayout::SSBO_DEBUG_DRAW_RECTANGLE, "SSBO_DEBUG_DRAW_RECTANGLE");
    checkSlot(ShaderBindingLayout::SSBO_DEBUG_DRAW_AABB, "SSBO_DEBUG_DRAW_AABB");
    checkSlot(ShaderBindingLayout::SSBO_DEBUG_DRAW_BOX, "SSBO_DEBUG_DRAW_BOX");
    checkSlot(ShaderBindingLayout::SSBO_DEBUG_DRAW_CONE, "SSBO_DEBUG_DRAW_CONE");
    checkSlot(ShaderBindingLayout::SSBO_DEBUG_DRAW_SPHERE, "SSBO_DEBUG_DRAW_SPHERE");
    // Per-cluster reflection-probe bitmask (issue #705).
    checkSlot(ShaderBindingLayout::SSBO_REFLECTION_PROBE_GRID, "SSBO_REFLECTION_PROBE_GRID");

    // Terrain virtual texture (#715) and DDGI v2 (#707), added together because
    // they COLLIDED: both branches independently claimed 79/80 while in review,
    // and #715 merged first. Nothing caught it. The two blocks live in different
    // parts of ShaderBindingLayout.h, so git auto-merged them into a header with
    // two constants per slot and no textual conflict; this list is curated by
    // hand and neither family was in it; and the GLSL literals only disagree
    // with C++ once someone renumbers one side. The result would have been two
    // unrelated buffers bound to one slot -- terrain page-feedback writes
    // landing in the DDGI probe-aux buffer, which reads as "GI is subtly wrong"
    // and "the VT loop never converges", neither of them near the cause.
    //
    // The other SSBO families (VSM, prefix-sum, fluid alternates) are still
    // absent from this list. Adding them is worth doing, but is an audit rather
    // than a merge fix -- these two are here because this PR is where the
    // collision actually happened.
    //
    // Both families shrank in issue #1015, when their 80..83 turned out to be
    // above the Mesa SSBO cap (see SSBOSlotsFitTheMesaCeiling below): the
    // terrain VT's three buffers now share ONE constant (each is rebound before
    // its own use), and DDGI's stats block became the fixed header of the aux
    // buffer. One constant per family here is deliberate -- a second constant
    // aliasing the same number would be exactly the collision this list exists
    // to catch, so the sharing is expressed as one name, not two equal ones.
    checkSlot(ShaderBindingLayout::SSBO_TERRAIN_VT, "SSBO_TERRAIN_VT");
    checkSlot(ShaderBindingLayout::SSBO_DDGI_PROBE_AUX, "SSBO_DDGI_PROBE_AUX");
    // The GPU readback-stats channel (#721). On this list from day one, unlike
    // the families above, because it took the LAST free number in the SSBO
    // namespace -- a future addition that collides with it has nowhere to move
    // to, so the collision has to be loud at the moment it is introduced.
    checkSlot(ShaderBindingLayout::SSBO_GPU_STATS, "SSBO_GPU_STATS");
}

// =============================================================================
// SSBO Slots Fit The Mesa Ceiling (issue #1015)
// =============================================================================

// The GL 4.6 minimum for GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS is 8, and what
// a driver actually exposes is a product of its per-stage limits: Mesa gallium
// drivers (radeonsi on the AMD RX 5600 XT CI box, and every Mesa driver with
// 16 SSBOs per stage) report 5 graphics stages x 16 = 80 -- compute is not
// counted. NVIDIA reports 96, which is why bindings 80..83 worked on every
// dev box and failed only on the self-hosted runner, where the driver refused
// the shader at compile time:
//
//   layout(binding = 82) for 1 SSBOs exceeds the maximum number of SSBO
//   binding points (80)
//
// The UBO namespace's 84 does NOT bound the SSBO namespace. This is the L1
// contract test for that: every SSBO_* constant is below SSBO_BINDING_LIMIT,
// and the limit is exactly the Mesa value so nobody raises it to the NVIDIA
// one and calls the box broken again. The compile-time twin is the
// static_assert next to SSBO_BINDING_LIMIT; this test is the one that names
// the offender.
TEST(ShaderBindingLayout, SSBOSlotsFitTheMesaCeiling)
{
    EXPECT_EQ(ShaderBindingLayout::SSBO_BINDING_LIMIT, 80u)
        << "SSBO_BINDING_LIMIT is the Mesa ceiling (5 graphics stages x 16 SSBOs). Raising it to a "
           "vendor-specific value (NVIDIA: 96) re-breaks the AMD CI box (issue #1015).";
    EXPECT_LT(ShaderBindingLayout::SSBO_HIGHEST_BINDING, ShaderBindingLayout::SSBO_BINDING_LIMIT);

    auto expectBelowLimit = [](u32 slot, const char* name)
    {
        EXPECT_LT(slot, ShaderBindingLayout::SSBO_BINDING_LIMIT)
            << name << " = " << slot << " is at or above GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS on Mesa (80); "
            << "the shader declaring it will not compile on the AMD CI box (issue #1015).";
    };

    // The four that moved in #1015, by name, so a regression names the family.
    expectBelowLimit(ShaderBindingLayout::SSBO_TERRAIN_VT, "SSBO_TERRAIN_VT");
    expectBelowLimit(ShaderBindingLayout::SSBO_DDGI_PROBE_AUX, "SSBO_DDGI_PROBE_AUX");
    // The next-highest families, which are the ones a future addition is most
    // likely to stack on top of.
    expectBelowLimit(ShaderBindingLayout::SSBO_VSM_LOCAL_LIGHTS, "SSBO_VSM_LOCAL_LIGHTS");
    expectBelowLimit(ShaderBindingLayout::SSBO_VSM_STATS, "SSBO_VSM_STATS");
    expectBelowLimit(ShaderBindingLayout::SSBO_TERRAIN_NODE_LIST_OUT, "SSBO_TERRAIN_NODE_LIST_OUT");
    expectBelowLimit(ShaderBindingLayout::SSBO_GPU_STATS, "SSBO_GPU_STATS");
    expectBelowLimit(ShaderBindingLayout::SSBO_BONE_PULL, "SSBO_BONE_PULL");
    expectBelowLimit(ShaderBindingLayout::SSBO_VERTEX_PULL, "SSBO_VERTEX_PULL");
}

// =============================================================================
// Animation Constants Consistency
// =============================================================================

TEST(ShaderBindingLayout, AnimationConstantsConsistency)
{
    EXPECT_EQ(UBOStructures::AnimationConstants::MAX_BONES,
              UBOStructures::AnimationUBO::MAX_BONES)
        << "MAX_BONES constants must be synchronized";
}

// =============================================================================
// ShaderConstantGenerator Output
// =============================================================================

TEST(ShaderBindingLayout, ShaderConstantGeneratorRoundTrip)
{
    std::string animDefines = UBOStructures::ShaderConstantGenerator::GetAnimationDefines();
    std::string expected = "#define MAX_BONES " +
                           std::to_string(UBOStructures::AnimationConstants::MAX_BONES) + "\n";
    EXPECT_EQ(animDefines, expected);

    std::string lightDefines = UBOStructures::ShaderConstantGenerator::GetLightingDefines();
    std::string expectedLight = "#define MAX_LIGHTS " +
                                std::to_string(UBOStructures::MultiLightUBO::MAX_LIGHTS) + "\n";
    EXPECT_EQ(lightDefines, expectedLight);
}

// =============================================================================
// UBO Binding Name Validation
// =============================================================================

TEST(ShaderBindingLayout, KnownUBOBindingRecognized)
{
    EXPECT_TRUE(ShaderBindingLayout::IsKnownUBOBinding(ShaderBindingLayout::UBO_CAMERA, "CameraMatrices"));
    EXPECT_TRUE(ShaderBindingLayout::IsKnownUBOBinding(ShaderBindingLayout::UBO_MATERIAL, "PBRMaterialProperties"));
    EXPECT_TRUE(ShaderBindingLayout::IsKnownUBOBinding(ShaderBindingLayout::UBO_PARTICLE_MESH_INSTANCE, "MeshInstanceData"));
    EXPECT_FALSE(ShaderBindingLayout::IsKnownUBOBinding(ShaderBindingLayout::UBO_PARTICLE_MESH_INSTANCE, "ModelMatrices"));
    EXPECT_TRUE(ShaderBindingLayout::IsKnownUBOBinding(ShaderBindingLayout::UBO_ANIMATION, "AnimationMatrices"));
    EXPECT_TRUE(ShaderBindingLayout::IsKnownUBOBinding(ShaderBindingLayout::UBO_SHADOW, "ShadowData"));
    EXPECT_TRUE(ShaderBindingLayout::IsKnownUBOBinding(ShaderBindingLayout::UBO_TERRAIN, "TerrainData"));
    EXPECT_TRUE(ShaderBindingLayout::IsKnownUBOBinding(ShaderBindingLayout::UBO_FOLIAGE, "FoliageParams"));
    EXPECT_TRUE(ShaderBindingLayout::IsKnownUBOBinding(ShaderBindingLayout::UBO_DECAL, "DecalData"));
}

TEST(ShaderBindingLayout, UnknownUBOBindingRejected)
{
    EXPECT_FALSE(ShaderBindingLayout::IsKnownUBOBinding(100, "SomethingRandom"));
    EXPECT_FALSE(ShaderBindingLayout::IsKnownUBOBinding(ShaderBindingLayout::UBO_CAMERA, "SomethingRandom"));
}

// =============================================================================
// Texture Slot Fits GL Minimum
// =============================================================================

TEST(ShaderBindingLayout, AllTextureSlotsWithinGLMinimum)
{
    // GL 4.6 guarantees at least 80 combined texture image units
    EXPECT_LT(ShaderBindingLayout::TEX_PRECIPITATION_NOISE, 80u);
}

// =============================================================================
// UBO GetSize() Matches sizeof()
// =============================================================================

TEST(ShaderBindingLayout, UBOGetSizeMatchesSizeof)
{
    EXPECT_EQ(UBOStructures::CameraUBO::GetSize(), sizeof(UBOStructures::CameraUBO));
    EXPECT_EQ(UBOStructures::PBRMaterialUBO::GetSize(), sizeof(UBOStructures::PBRMaterialUBO));
    EXPECT_EQ(UBOStructures::ModelUBO::GetSize(), sizeof(UBOStructures::ModelUBO));
    EXPECT_EQ(UBOStructures::AnimationUBO::GetSize(), sizeof(UBOStructures::AnimationUBO));
    EXPECT_EQ(UBOStructures::MultiLightUBO::GetSize(), sizeof(UBOStructures::MultiLightUBO));
    EXPECT_EQ(UBOStructures::ShadowUBO::GetSize(), sizeof(UBOStructures::ShadowUBO));
    EXPECT_EQ(UBOStructures::TerrainUBO::GetSize(), sizeof(UBOStructures::TerrainUBO));
    EXPECT_EQ(UBOStructures::BrushPreviewUBO::GetSize(), sizeof(UBOStructures::BrushPreviewUBO));
    EXPECT_EQ(UBOStructures::FoliageUBO::GetSize(), sizeof(UBOStructures::FoliageUBO));
    EXPECT_EQ(UBOStructures::DecalUBO::GetSize(), sizeof(UBOStructures::DecalUBO));
    EXPECT_EQ(UBOStructures::IBLParametersUBO::GetSize(), sizeof(UBOStructures::IBLParametersUBO));
}
