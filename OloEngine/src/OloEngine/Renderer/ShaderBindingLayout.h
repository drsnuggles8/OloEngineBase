#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/Water/WaterWake.h"
// The water-disturbance encoding contract (issue #967). Included for
// WaterDisturbance::kMaxSplatsPerFrame, which sizes WaterDisturbanceUBO's splat
// array below. Taking the constant rather than repeating the literal is the
// point: the C++ struct, the GLSL block and the CPU-side queue are then one
// number, and the header itself pulls in nothing but Core/Base.h + glm.
#include "OloEngine/Renderer/Water/WaterDisturbanceField.h"
// The foliage interaction field (issue #1238). Included for the same reason as
// the line above: FoliageInteractionSlot and kFoliageInteractionSlots size the
// influence array in FoliageUBO, and taking the type and the count from their
// owner is what keeps the C++ block, the GLSL block and the CPU-side field one
// description. That header pulls in nothing but Core/Base.h + glm.
#include "OloEngine/Terrain/Foliage/FoliageInteraction.h"
#include <glm/glm.hpp>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace OloEngine
{
    // =============================================================================
    // UNIFORM BUFFER OBJECT STRUCTURES
    // =============================================================================

    // @brief Namespace containing all UBO structure definitions for shader binding
    //
    // These structures define the exact memory layout expected by shaders and must
    // match the corresponding GLSL uniform block layouts for proper data binding.
    namespace UBOStructures
    {
        struct CameraUBO
        {
            glm::mat4 ViewProjection;
            glm::mat4 View;
            glm::mat4 Projection;
            glm::vec3 Position;
            f32 Pad0;
            // Forward and deferred velocity writers project PrevTransform
            // with this matrix. Both use the current frame's render origin.
            // Equals ViewProjection on the first frame so velocity is zero
            // on static pixels. Shaders that do not need it declare a
            // CameraMatrices block that stops at `_padding0` (the GLSL
            // spelling of the `Pad0` above); std140 allows the C++-side
            // buffer to carry extra trailing bytes.
            glm::mat4 PrevViewProjection;
            // Camera-relative render origin (issue #429). Geometry is uploaded
            // with world positions shifted by this, so the worldPos a shader
            // sees is *relative*. Lighting/fog differences are invariant, but a
            // shader that samples an ABSOLUTE-world *pattern* (triplanar tiling,
            // procedural noise, world-anchored wave phase) must add this back:
            // absWorldPos = relativeWorldPos + u_RenderOrigin. Appended after
            // PrevViewProjection so existing shaders that stop earlier are
            // unaffected (std140 trailing-byte tolerance). Zero within the first
            // grid cell, so the add-back is a no-op near origin.
            glm::vec3 RenderOrigin = glm::vec3(0.0f);
            // The selected lighting tap (issue #1526): LightingTap as a float,
            // in what was this block's padding lane. CommandDispatch sets it on
            // the main view's colour passes; every other writer leaves 0, so a
            // probe, mirror or shadow view renders its ordinary frame. GLSL:
            // u_LightingTap (include/CameraCommon.glsl).
            f32 LightingTap = 0.0f;
            // The SHADER-RECONSTRUCTION flavour of Projection (#691).
            // `Projection` above carries the rasterizer flavour (full F: y flip
            // + z remap on Vulkan), which every `gl_Position` consumer needs —
            // but a shader doing its own `(clip.z/clip.w)*0.5+0.5`, extracting
            // near/far from rows 2/3, or inverting the matrix needs the
            // row-flip-only flavour, or the z remap is double-applied
            // (ADR 0011 (59): a seam is defined by how a value is READ).
            // On GL both members are identical. Appended so every existing
            // truncated CameraMatrices declaration stays valid (std140
            // trailing-byte tolerance, same as RenderOrigin above).
            // Writers using the CAPTURE flavour for `Projection` (sky/IBL/DDGI
            // face bakes: z remap WITHOUT y flip) fill this with the RAW
            // matrix — their math sibling has neither flip nor remap.
            glm::mat4 ProjectionForReconstruction = glm::mat4(1.0f);
            // Screen-space AO for the FORWARD shaders' ambient term (issue
            // #1452): x = live (the AO buffer is bound at TEX_SSAO and means
            // something), y = strength, zw reserved. A PER-VIEW value, which is
            // why it rides the camera block: the main view's forward colour
            // passes set it, and every other view — a mirrored replay, a probe
            // or IBL capture, a shadow view — leaves it at the zero default.
            // Read through include/ForwardScreenSpaceAO.glsl.
            glm::vec4 ScreenSpaceAOParams = glm::vec4(0.0f);
            // The TAA jitter's screen offset (#1552): xy this frame's, zw the
            // previous frame's, in VELOCITY units -- the uploaded projection's
            // NDC times 0.5 (Renderer3D's CurrJitterUV / PrevJitterUV). Each
            // jittered view-projection moves every vertex by one constant
            // offset, so a difference of two jittered positions moves by the
            // jitter's change even where nothing moved; every velocity writer
            // subtracts these (include/CameraCommon.glsl, oloVelocityFromNdc)
            // and static content writes zero. Zero on every unjittered view.
            glm::vec4 JitterUV = glm::vec4(0.0f);

            static constexpr u32 GetSize()
            {
                return sizeof(CameraUBO);
            }
        };

        // std140 layout sanity check for CameraUBO — mirrors the GLSL
        // CameraMatrices block. A drift (ABI change, padding tweak, extra
        // field) fails compile-time instead of producing silently-wrong
        // matrices at runtime. Expected: 3*mat4(192) + vec3+pad(16) +
        // mat4(64) + vec3+pad(16) = 288 B (the trailing vec3 is the
        // camera-relative render origin, issue #429; the trailing mat4 is the
        // reconstruction-flavour projection, issue #691 — 288 + 64 =
        // 352; the trailing vec4 is the forward screen-space AO lane, issue
        // #1452 — 368; then the TAA jitter's screen offsets, issue #1552 —
        // 384). Alignment is not asserted: GLM mat4 is not 16-byte-aligned by
        // default, but the C++-side SetData() call uploads the raw byte buffer
        // so only total size matters.
        static_assert(sizeof(CameraUBO) == 384, "CameraUBO std140 size drifted from GLSL expectation (384 B)");

        // @brief Per-light record in the multi-light UBO (binding 5). Packed
        // by Scene::ProcessScene3DSharedLogic; decoded in PBRCommon.glsl /
        // PBR_MultiLight.glsl. The w-channels carry type tags and shadow
        // indices — see the Scene-side packing for the encoding.
        struct MultiLightData
        {
            glm::vec4 Position;          // Position in world space (w = 1.0 for point/spot, 0.0 for directional)
            glm::vec4 Direction;         // Direction for directional/spot lights
            glm::vec4 Color;             // Light color and intensity (w = intensity)
            glm::vec4 AttenuationParams; // (constant, linear, quadratic, range)
            glm::vec4 SpotParams;        // (inner_cutoff, outer_cutoff, falloff, type)

            static constexpr u32 GetSize()
            {
                return sizeof(MultiLightData);
            }
        };

        struct MultiLightUBO
        {
            // MAX_LIGHTS=256 produces a UBO of ~20 KB.  Renderer3D::Init()
            // validates this at runtime against GL_MAX_UNIFORM_BLOCK_SIZE.
            static constexpr u32 MAX_LIGHTS = 256; // Maximum supported lights in the array

            i32 LightCount;                    // Number of active lights
            i32 MaxLights;                     // Maximum supported lights
            i32 ShadowCasterCount;             // Number of shadow-casting lights
            i32 DirectionalLightCount;         // Number of directional lights (always at start of array)
            MultiLightData Lights[MAX_LIGHTS]; // Array of light data

            static constexpr u32 GetSize()
            {
                return sizeof(MultiLightUBO);
            }
        };

        // @brief Animation limits and constants for bone matrix uploads
        // Must match the corresponding GLSL shader array sizes
        struct AnimationConstants
        {
            static constexpr u32 MAX_BONES = 100; // Maximum bone matrices per animated mesh

            // Compile-time validation for reasonable limits
            static_assert(MAX_BONES > 0, "MAX_BONES must be positive");
            static_assert(MAX_BONES <= 200, "MAX_BONES exceeds reasonable GPU limits");
            static_assert(MAX_BONES % 4 == 0, "MAX_BONES should be multiple of 4 for optimal GPU alignment");
        };

        struct PBRMaterialUBO
        {
            glm::vec4 BaseColorFactor;   // Base color (albedo) with alpha
            glm::vec4 EmissiveFactor;    // Emissive color
            f32 MetallicFactor;          // Metallic factor
            f32 RoughnessFactor;         // Roughness factor
            f32 NormalScale;             // Normal map scale
            f32 OcclusionStrength;       // AO strength
            i32 UseAlbedoMap;            // Use albedo texture
            i32 UseNormalMap;            // Use normal map
            i32 UseMetallicRoughnessMap; // Use metallic-roughness texture
            i32 UseAOMap;                // Use ambient occlusion map
            i32 UseEmissiveMap;          // Use emissive map
            i32 EnableIBL = 0;           // Enable IBL
            i32 ApplyGammaCorrection;    // Whether to apply gamma correction in this pass
            f32 AlphaCutoff = 0.5f;      // Alpha cutoff for MASK mode
            i32 EnableLightProbes;       // Enable light probe indirect diffuse
            f32 IBLIntensity = 1.0f;     // Runtime IBL strength multiplier
            i32 AlphaMode = 0;           // 0=Opaque, 1=Mask, 2=Blend (matches AlphaMode enum)
            i32 WetSurface = 0;          // WetSurface in Material.h

            // PHYSICAL TRANSMISSION / IOR / VOLUME (issue #970).
            //
            // INSERTED HERE, BEFORE HeapOffsets, NOT APPENDED AFTER IT. The
            // heap-offset lanes must stay LAST: include/BindlessHeap.glsl and
            // CommandDispatch::WriteMaterialHeapOffsets both index them as the
            // trailing block, and a slot-based (non-bindless) shader declares
            // only the PREFIX ending before them. Putting these six scalars in
            // front keeps BOTH of those true -- the prefix simply grows by 32 B
            // and the offsets move as one.
            //
            // Every field is neutral at its default, so a material that never
            // touches the new Material setters uploads exactly the bytes it
            // uploaded before: transmission 0 makes the shader skip the closure
            // entirely, and sigma 0 makes exp(-sigma * d) == 1.
            //
            // Bare scalars rather than a vec3 for the sigma: std140 aligns a
            // vec3 to 16 B, so a `vec3 AttenuationSigma` here would insert
            // invisible padding that the GLSL side would have to reproduce
            // exactly. Three floats have no such trap.
            f32 TransmissionFactor = 0.0f; // KHR_materials_transmission, 0 = no transmission
            f32 IOR = 1.5f;                // KHR_materials_ior, 1.5 == the F0 0.04 the shaders assume
            f32 ThicknessFactor = 0.0f;    // KHR_materials_volume, 0 = thin-walled
            // Beer-Lambert extinction, derived on the CPU by
            // Material::GetAttenuationSigma so no infinity ever reaches GLSL.
            f32 AttenuationSigmaR = 0.0f;
            f32 AttenuationSigmaG = 0.0f;
            f32 AttenuationSigmaB = 0.0f;
            // SKIN MATERIAL PROFILE (issue #1231). The first two took over the
            // block's two spare lanes -- which is what spare lanes are for, and
            // keeps the addition to 16 bytes rather than 32.
            //
            i32 MaterialKind = 0;     // MaterialKind enum: 0=Generic, 1=Snow, 2=Skin
            i32 SkinProfileSlot = 15; // kSkinProfileSlotNone -- "this material names no profile"

            // The profile's own contribution to THIS pass, resolved on the CPU
            // by SkinProfileTable so the shader never dereferences an asset.
            // Bare scalars rather than a vec3 for the same std140 reason as the
            // attenuation sigma above: a vec3 here would align to 16 B and
            // insert padding the GLSL side would have to reproduce exactly.
            //
            // The tint is LINEAR Rec.709, unitless [0,1]; 1,1,1 is neutral and
            // is what a non-skin material uploads, so multiplying by it
            // unconditionally is a no-op rather than a branch.
            f32 SkinSpecularTintR = 1.0f;
            f32 SkinSpecularTintG = 1.0f;
            f32 SkinSpecularTintB = 1.0f;
            // SkinEvaluationModel (Renderer/SkinProfile.h) -- the versioned skin
            // transport, NOT the material kind and NOT the PBR closure version.
            i32 SkinEvaluationModel = 0;

            // THIN-REGION TRANSMISSION (issue #1242). The two lanes
            // SkinTransmissionScatterLane / SkinTransmissionScalingLane pack, so
            // that the FORWARD path (this UBO) and the DEFERRED path (the
            // per-frame profile table in DeferredLightingPass.cpp) hand
            // include/SkinTransmission.glsl the same two vec4s in the same
            // order. See Renderer/SkinTransmission.h for what is in them.
            //
            // GENUINE vec4s HERE, unlike the sigma and the specular tint above,
            // and it is the OFFSET that makes them safe rather than a change of
            // heart about std140: the prefix ends at exactly 144 bytes, which is
            // 16-byte aligned, so these two land on their natural alignment and
            // std140 inserts NOTHING. Putting them after the four scalars below
            // instead would have padded 184 up to 192 invisibly — the very trap
            // those comments warn about. Order here is load-bearing.
            //
            // Neutral at their defaults: an all-zero scatter lane makes the
            // transmittance black, so a material that never touches the new
            // setters transmits nothing rather than glowing.
            glm::vec4 SkinTransmitScatter{ 0.0f, 0.0f, 0.0f, 0.0f };
            glm::vec4 SkinTransmitScaling{ 0.0f, 0.0f, 0.0f, 0.0f };

            // THE LAYERED SPECULAR LANE (issue #1243), packed by
            // SkinSpecularLane so that this UBO and the deferred path's
            // per-frame profile table are handed the same four numbers in the
            // same order.
            //
            //   x = LobeMix (w)              y = LobeRoughnessScale (s)
            //   z = NormalVarianceStrength   w = 0, reserved
            //
            // INSERTED HERE, at 176, and not after the four scalars below, for
            // the reason the two lanes above are where they are: 176 is
            // 16-byte aligned, so std140 inserts NOTHING. Putting it after the
            // scalars would have padded the block invisibly — the trap those
            // comments warn about — and the static_assert below is what stops
            // that happening by accident.
            //
            // NEUTRAL AT ALL-ZERO, and it takes ALL of the lane being zero: a
            // zero LobeMix alone is the single-lobe answer but still shades at
            // whatever roughness the filter produced, so it is the zero in .z
            // that makes a material which never touches the new setters shade
            // exactly as it did.
            glm::vec4 SkinSpecularLane{ 0.0f, 0.0f, 0.0f, 0.0f };

            // THE ORAL SURFACE LANE (issue #1245), packed by SkinOralLane so
            // that this UBO and the deferred path's per-frame profile table are
            // handed the same four numbers in the same order.
            //
            //   x = CoatStrength   y = CoatRoughness
            //   z = CoatF0 (DERIVED from the authored CoatIor, on the CPU, so
            //       there is no second opinion about the conversion in any
            //       shader)                                w = CavityOcclusion
            //
            // INSERTED HERE, at 192, and not after the four scalars below, for
            // the reason the three lanes above are where they are: 192 is
            // 16-byte aligned, so std140 inserts NOTHING, while putting it after
            // the scalars would have padded the block invisibly. The
            // static_assert below is what stops that happening by accident.
            //
            // NEUTRAL AT ALL-ZERO, and unlike the layered-specular lane it takes
            // only x: a zero CoatStrength skips the coat entirely (the
            // attenuation is 1 and the lobe is never evaluated), and a zero .w
            // leaves the transmitted term untouched. So a material that never
            // touches the new setters shades exactly as it did.
            glm::vec4 SkinOralLane{ 0.0f, 0.0f, 0.0f, 0.0f };

            // THE THREE OCULAR LANES (issue #1244), packed by
            // SkinOcularCorneaLane / SkinOcularIrisLane / SkinOcularResponseLane
            // so that every path is handed the same twelve numbers in the same
            // order.
            //
            //   Cornea:   x = eta (DERIVED from CorneaIor)
            //             y = curvature ratio (DERIVED: EyeRadius / CorneaRadius)
            //             z = iris plane depth, eye radii (DERIVED)
            //             w = limbus cosine (DERIVED from IrisRadius / EyeRadius)
            //   Iris:     x = iris radius, eye radii   y = pupil radius, disc units
            //             z = limbal ring width, disc units
            //             w = OcularStrength -- THE MASTER SWITCH
            //   Response: x = LimbalRingStrength   y = PupilDarkening
            //             z = IrisConcavity        w = RefractionStrength
            //
            // READ IN THE MATERIAL STAGE ON EVERY PATH, which is the structural
            // difference from the oral lane above it and the reason there is no
            // fourth deferred profile table: a refraction changes WHICH surface
            // point you are looking at, so it resolves in PBR_GBuffer*.glsl and
            // PBR_MultiLight*.glsl and the deferred lighting pass never sees it.
            //
            // INSERTED HERE, at 208/224/240, each on a 16-byte boundary, for the
            // reason the four lanes above are where they are: std140 then
            // inserts NOTHING, while putting them after the trailing scalars
            // would have padded the block invisibly. The static_asserts below
            // are what stop that happening by accident.
            //
            // NEUTRAL WHEN THE MASTER IS ZERO, which an all-zero lane triple
            // satisfies: ApplySkinOcularSurface returns its inputs untouched, so
            // a material that never touches the new setters shades exactly as it
            // did. Note that all-zero is INERT rather than meaningful for the
            // other eleven components -- an eta of 0 refracts to nothing -- and
            // that is safe only because the master gates them all.
            glm::vec4 SkinOcularCorneaLane{ 0.0f, 0.0f, 0.0f, 0.0f };
            glm::vec4 SkinOcularIrisLane{ 0.0f, 0.0f, 0.0f, 0.0f };
            glm::vec4 SkinOcularResponseLane{ 0.0f, 0.0f, 0.0f, 0.0f };

            // The FOURTH ocular lane (issue #1244): the iris tint.
            //
            //   xyz = IrisColor (LINEAR Rec.709)   w = iris edge band (derived)
            //
            // A fourth lane for three numbers, because all twelve components
            // above carry a value and std140 will not pack a vec3 into another
            // vec4's tail. See SkinOcularTintLane.
            //
            // NOTE THAT ALL-ZERO IS *BLACK*, NOT NEUTRAL, for this one: the
            // colour is multiplied in, so the neutral value is WHITE. That is
            // safe only because SkinOcularIrisLane.w gates the whole block, and
            // it is the one place in this UBO where a zeroed lane is not the
            // no-op — which is why it is said here rather than assumed.
            glm::vec4 SkinOcularTintLane{ 0.0f, 0.0f, 0.0f, 0.0f };

            // The thickness map (issue #1242). The flag gates the sample; the
            // offset is how the BINDLESS path reaches the texture.
            //
            // WHY THE OFFSET IS A BARE SCALAR AND NOT A FOURTH HeapOffsets LANE.
            // Every lane of the existing three is taken — [2].w is
            // OLO_MATERIAL_SAMPLER_OFFSET on Vulkan (ADR 0011 (101)), so there
            // is no spare — and growing the array to [4] would re-mirror its
            // size in include/BindlessHeap.glsl, in WriteMaterialHeapOffsets and
            // in every shader that declares the block. A scalar has none of the
            // uvec4 padding problem the array exists to dodge, because the
            // problem was `uint[9]`'s 16-byte stride and this is not an array.
            i32 UseThicknessMap = 0;
            u32 ThicknessMapHeapOffset = 0xFFFFFFFFu; // RHI::kNullHeapOffset — "no map"

            // THE PER-DRAW THICKNESS, MILLIMETRES, precomputed on the CPU by
            // SkinThicknessBaseMM as `thicknessFactor (metres) x ThicknessScale`.
            //
            // PRECOMPUTED BECAUSE A UNIT CONVERSION IS A PHYSICAL DECISION, and
            // Renderer/SkinTransmission.h's opening rule puts those on the CPU
            // where a test can look at them. It also means the profile's
            // ThicknessScale does not need a lane of its own: the shader
            // multiplies this by the thickness map's red channel and has a
            // thickness in millimetres, with no constant of its own anywhere.
            //
            // 0 means "no thickness authored", which transmits nothing.
            f32 SkinThicknessBaseMM = 0.0f;

            // THE PER-DRAW PORE-BAND GAIN (issue #1243), resolved on the CPU by
            // SkinDetailStrength from the profile's two detail fields and the
            // entity's APPLIED morph weights.
            //
            // PER DRAW AND NOT PER PROFILE, which is why it is here and not in
            // the lane above: the expression is a property of the ENTITY, and
            // two heads sharing one profile are not making the same face. The
            // deferred path needs no copy of it — the detail normal is applied
            // where the normal is BUILT, so by the time the lighting pass runs
            // it is already in the G-Buffer.
            //
            // 0 is neutral (the authored normal map untouched); -1 removes the
            // pore band entirely and is the exact "detail off" control arm. See
            // Renderer/SkinLayeredSpecular.h.
            //
            // It also takes over the slot the explicit Pad0 used to hold, which
            // is what pads the prefix from 204 to 208 and keeps HeapOffsets on
            // its natural 16-byte boundary — so this addition costs no bytes.
            f32 SkinDetailStrength = 0.0f;

            // PER-MATERIAL HEAP OFFSETS (issue #691, ADR 0011 amendment (32)).
            //
            // WHY THESE LIVE HERE AND NOT IN THE SHARED OFFSET TABLE. That table is
            // indexed by `TEX_*` slot and published by `HeapBinding::FlushOffsets()`
            // — right for a PASS, which binds a handful of inputs once. A MATERIAL's
            // nine textures change per draw, so routing them through it would upload
            // the whole table every draw: exactly the per-draw cost bindless exists
            // to remove. This UBO is ALREADY uploaded per material, so carrying nine
            // more integers is free, and the nine `glBindTextureUnit` calls
            // BindPBRTextures used to issue go away.
            //
            // uvec4-shaped for the same std140 reason as the shared table: a
            // `uint[9]` pads to a 16-byte stride and would read every fourth entry,
            // sampling three wrong textures out of four — silently, and with
            // entirely plausible output.
            //
            // Order is fixed and mirrored by OLO_MATERIAL_* in include/BindlessHeap.glsl:
            //   [0] = .x albedo   .y metallicRoughness .z normal    .w ao
            //   [1] = .x emissive .y environment       .z irradiance .w prefilter
            //   [2] = .x brdfLut  .y unused            .z unused    .w unused
            // ([2].y / [2].z carried the Phong diffuse / specular maps until #1499.)
            // Vulkan keeps the five map lanes, uses [2].w for the sampler's
            // heap index, and [1].yzw for the static deferred material table's
            // address low/high words and record count (ADR 0011 (101)). Zero
            // address/count disables that table; these are not texture offsets.
            // A slot holding kNullHeapOffset means "no map"; the shader's existing
            // Use*Map flags already gate whether it samples at all.
            glm::uvec4 HeapOffsets[3]{};

            static constexpr u32 GetSize()
            {
                return sizeof(PBRMaterialUBO);
            }
        };
        static_assert(sizeof(PBRMaterialUBO) % 16 == 0, "PBRMaterialUBO must be 16-byte aligned for std140");

        struct ModelUBO
        {
            glm::mat4 Model;
            glm::mat4 Normal; // transpose(inverse(model))
            i32 EntityID;
            i32 PadEntity[3];
            // Previous-frame world transform for per-object motion vectors.
            // Equals Model for static objects or on the first frame so the
            // resulting velocity is zero.
            glm::mat4 PrevModel;

            static constexpr u32 GetSize()
            {
                return sizeof(ModelUBO);
            }
        };

        // Per-draw staging record: CommandDispatch's UploadModelInstance copies it
        // into the InstanceBuffer SSBO entry (InstanceData). No GLSL block
        // mirrors it any more; the size pin keeps the struct from growing silently.
        // Expected: mat4(64) + mat4(64) + int+pad(16) + mat4(64) = 208 B.
        static_assert(sizeof(ModelUBO) == 208, "ModelUBO std140 size drifted from GLSL expectation (208 B)");

        struct AnimationUBO
        {
            static constexpr u32 MAX_BONES = AnimationConstants::MAX_BONES; // Use centralized constant
            glm::mat4 BoneMatrices[MAX_BONES];

            static constexpr u32 GetSize()
            {
                return sizeof(AnimationUBO);
            }

            // Compile-time validation to ensure shader compatibility
            static_assert(MAX_BONES == AnimationConstants::MAX_BONES, "AnimationUBO::MAX_BONES must match AnimationConstants::MAX_BONES");
            static_assert(sizeof(BoneMatrices) == MAX_BONES * sizeof(glm::mat4), "BoneMatrices array size mismatch");
        };

        // @brief Shader constant generation utilities
        // These functions generate GLSL preprocessor defines to inject C++ constants into shaders
        struct ShaderConstantGenerator
        {
            static std::string GetAnimationDefines()
            {
                return std::string("#define MAX_BONES ") + std::to_string(AnimationConstants::MAX_BONES) + "\n";
            }

            static std::string GetLightingDefines()
            {
                return std::string("#define MAX_LIGHTS ") + std::to_string(MultiLightUBO::MAX_LIGHTS) + "\n";
            }

            static std::string GetAllShaderDefines()
            {
                return GetAnimationDefines() + GetLightingDefines();
            }
        };

        struct IBLParametersUBO
        {
            f32 Roughness;
            f32 ExposureAdjustment; // Was padding; repurposed to serve an actual purpose
            f32 IBLIntensity;       // Was padding; repurposed to serve an actual purpose
            f32 IBLRotation;        // Environment rotation angle (repurposed from padding)

            static constexpr u32 GetSize()
            {
                return sizeof(IBLParametersUBO);
            }
        };

        // @brief The CubemapBlend shader's parameters (issue #1993): a
        // time-of-day sky blends the IBL maps of two keyframe bakes, one face
        // and mip level per draw. Bound at UBO_USER_0 (binding 7) while
        // IBLPrecompute::BlendCubemaps runs. GLSL twin: CubemapBlendParams in
        // CubemapBlend.glsl.
        struct CubemapBlendParamsUBO
        {
            f32 BlendFactor; // 0 = the earlier keyframe, 1 = the later
            f32 BlendLod;    // the mip level being written
            f32 Pad0;
            f32 Pad1;

            static constexpr u32 GetSize()
            {
                return sizeof(CubemapBlendParamsUBO);
            }
        };
        static_assert(sizeof(CubemapBlendParamsUBO) == 16, "CubemapBlendParamsUBO must match the std140 CubemapBlendParams block");

        // @brief Parameters for the *advanced* (quality-configurable) IBL
        // generation shaders: IBLPrefilterImportance, BRDFIntegrationAdvanced and
        // IrradianceConvolutionAdvanced. Bound at UBO_USER_0 (binding 7) during the
        // offline IBL bake — only one IBL generator shader is ever bound at a time,
        // so it can share the slot with IBLParametersUBO used by the legacy path.
        //
        // std140: a uniform block is rounded up to a multiple of vec4 (16 B); this
        // packs the active fields into the first vec4 and pads to a second so the
        // C++ struct size and the GLSL block size agree exactly.
        struct IBLAdvancedParamsUBO
        {
            f32 Roughness;             // [0,1] perceptual roughness for the current mip
            f32 QualityMultiplier;     // scales effective sample count in-shader
            i32 SampleCount;           // Monte-Carlo sample count (already quality-scaled by C++)
            i32 UseImportanceSampling; // 0/1 — fall back to a flat hemisphere sweep when 0
            i32 SourceResolution;      // source cubemap face resolution, for mip-bias firefly suppression
            i32 Pad0 = 0;
            i32 Pad1 = 0;
            i32 Pad2 = 0;

            static constexpr u32 GetSize()
            {
                return sizeof(IBLAdvancedParamsUBO);
            }
        };

        // 5 scalars (offsets 0,4,8,12,16) + 3 pad ints → 32 B, matching the
        // std140 `IBLAdvancedParams` block in IBLPrefilterImportance.glsl,
        // IrradianceConvolutionAdvanced.glsl and BRDFIntegrationAdvanced.glsl.
        static_assert(sizeof(IBLAdvancedParamsUBO) == 32, "IBLAdvancedParamsUBO std140 size drifted from GLSL expectation (32 B)");

        // @brief Terrain rendering parameters
        struct TerrainUBO
        {
            glm::vec4 WorldSizeAndHeightScale; // xy = world size X/Z, z = height scale, w = chunk size
            glm::vec4 TerrainParams;           // x = texel size, y = inv heightmap res, z = layerCount, w = triplanarSharpness
            i32 HeightmapResolution;
            // 0 = the patch VBO carries baked chunk geometry (the pre-#714 path,
            // and still what the shadow-caster draws use); 1 = the VBO is the
            // shared unit grid and the vertex stage derives its terrain rect
            // from the GPU-built visible-node list at SSBO 59.
            i32 GpuDrivenMode = 0;
            i32 GpuPatchGridRes = 0; // vertices per patch edge (K) in GPU-driven mode
            // 0 = colour pass, 1 = depth prepass that also writes the view normal, 2 = depth only.
            i32 Prepass = 0;
            glm::vec4 TessFactors;          // x = inner, y = +X edge, z = -X edge, w = +Z edge
            glm::vec4 TessFactors2;         // x = -Z edge, y = morphFactor, z = LODLevel, w = tessEnabled flag
            glm::vec4 LayerTilingScales0;   // Tiling scales for layers 0-3
            glm::vec4 LayerTilingScales1;   // Tiling scales for layers 4-7
            glm::vec4 LayerBlendSharpness0; // Height blend sharpness for layers 0-3
            glm::vec4 LayerBlendSharpness1; // Height blend sharpness for layers 4-7

            // Virtual texturing (issue #715). Every terrain shader sees these
            // through the single block declaration in
            // include/TerrainParamsBlock.glsl whether or not it has a VT
            // branch — the block is declared once, so they all agree.
            //
            // Packed rather than named one-per-field because they cross into
            // GLSL as four vec4s; the ONE owner of the packing is
            // TerrainVirtualTexture::FillShaderParams, and the GLSL twin is
            // oloVTUnpackParams() in include/TerrainVirtualTexture.glsl.
            glm::vec4 VTParams0{ 0.0f }; // x = pagesWide, y = pageTexels, z = borderTexels, w = tileTexels
            glm::vec4 VTParams1{ 0.0f }; // x = cacheTexels, y = maxMip, zw = feedback dimensions
            glm::vec4 VTParams2{ 0.0f }; // x = enabled, y = feedback frame slot, z = downscale, w = log2(downscale)
            glm::vec4 VTParams3{ 0.0f }; // x = sectorsWide, y = trilinear, zw = reserved

            // The adaptive sector table (issue #715): two vec4s per
            // sector, row-major. Rides this UBO because the SSBO namespace has
            // exactly one free binding under the 84 minimum and a 2 KB fixed
            // array does not earn it. Mirrors kVTMaxSectorCount in
            // Terrain/VirtualTexture/TerrainVirtualTextureTypes.h — the
            // static_assert lives in TerrainVirtualTexture.cpp, where both are
            // visible. Packing owner: FillShaderSectorTable; GLSL twin:
            // u_TerrainVTSectors in include/TerrainParamsBlock.glsl, decoded
            // by oloVTDecodeSector().
            //   [2i]     = (uvPosX, uvPosY, uvSize, derivativeScale)
            //   [2i + 1] = (maxMip, ready, reserved, reserved)
            static constexpr u32 kTerrainVTMaxSectors = 64;
            glm::vec4 VTSectors[2 * kTerrainVTMaxSectors]{};

            // The ambient ladder's rung controls (issue #1336), filled at
            // dispatch from DeferredLightingPass::AmbientLadderControls() so the
            // forward terrain shaders take the SAME rung the deferred pass does:
            // x = EnableIBL, y = EnableLightProbes, z = IBLIntensity, w = unused.
            glm::vec4 AmbientLadder{ 0.0f, 0.0f, 1.0f, 0.0f };

            // Two-scale layer sampling (issue #1721): x = far tiling ratio
            // (0 = each layer at its own tiling only), y = near distance,
            // z = far distance, w = the ledges. Packing owner:
            // TerrainSurfaceShading::PackLayerScale (Terrain/TerrainSurfaceShading.h),
            // which is also where the constants live. Zero-initialised, so a
            // draw that fills nothing (the voxel shaders, the shadow casters)
            // samples at one scale.
            glm::vec4 LayerScale{ 0.0f };

            // The macro map (issue #1721): x = bound (0/1), y = tint scale,
            // z = wet albedo factor, w = wet roughness. Packing owner:
            // TerrainSurfaceShading::PackMacroParams. All zero with no map, and
            // the shaders then skip the macro step, leaving the surface as it
            // was.
            glm::vec4 MacroParams{ 0.0f };

            // xyz = terrain-local footprint eye, w = split distance per
            // metre of node span. Zero for ordinary terrain and casters.
            glm::vec4 PatchMorph{ 0.0f };

            // The terrain's form (issue #2173): x = relief map bound (0/1),
            // y = distance it is absent within, z = distance it is whole beyond,
            // w = open-sky map bound (0/1). Packing owner:
            // TerrainSurfaceShading::PackReliefParams. All zero without a form.
            glm::vec4 ReliefParams{ 0.0f };

            // Open ground past the material layers (issue #2173): x = drawn (0/1),
            // y = distance it is absent within, z = distance it is alone beyond,
            // w = index of the material layer that is its turf up close.
            // Packing owner: TerrainOpenGround::PackParams.
            glm::vec4 OpenGround{ 0.0f };

            // A closed sky over the snow (#2359): xyz = towards its brightest part, which
            // lies round the sun behind the cloud, w = how closed it is [0,1].
            glm::vec4 Overcast{ 0.0f, 1.0f, 0.0f, 0.0f };

            static constexpr u32 GetSize()
            {
                return sizeof(TerrainUBO);
            }
        };

        // @brief GPU terrain LOD quadtree descent params (binding 79, issue #714).
        //
        // Everything the GPU descent needs, precomputed so the shader is a
        // transcription of TerrainQuadtree::SelectNode rather than a second
        // implementation of it: the planes come from Frustum::Update() and
        // ProjScale from CalculateScreenSpaceError's
        // `viewProjection[1][1] * viewportHeight * 0.5`. GLSL twin:
        // TerrainCullParams in include/TerrainCullParams.glsl.
        struct TerrainCullUBO
        {
            // Terrain-LOCAL planes (xyz = normal, w = distance), normalized and
            // ordered Near, Far, Left, Right, Top, Bottom — Frustum::Planes order.
            glm::vec4 FrustumPlanes[6];
            glm::vec4 CameraAndProjScale{ 0.0f }; // xyz = terrain-local camera, w = projection scale
            glm::vec4 SizeAndTarget{ 0.0f };      // x/y = world size X/Z, z = split threshold, w = continuous LOD
            glm::uvec4 LevelParams{ 0u };         // x = max depth, y = visible capacity, z = patch grid K, w = max seam delta
            glm::uvec4 BufferParams{ 0u };        // x = node list capacity, y = LOD map resolution, z = total nodes, w = patch index count

            static constexpr u32 GetSize()
            {
                return sizeof(TerrainCullUBO);
            }
        };

        // @brief Brush preview UBO for terrain editing visualization (binding 11)
        struct BrushPreviewUBO
        {
            glm::vec4 BrushPosAndRadius; // xyz = world position, w = radius
            glm::vec4 BrushParams;       // x = active (1.0/0.0), y = falloff, z = mode (0=sculpt, 1=paint), w = unused

            static constexpr u32 GetSize()
            {
                return sizeof(BrushPreviewUBO);
            }
        };

        struct FoliageUBO
        {
            f32 Time;
            f32 WindStrength;
            f32 WindSpeed;
            f32 ViewDistance;
            f32 FadeStart;
            f32 AlphaCutoff;
            f32 PrevTime = 0.0f; // Previous-frame time for per-fragment wind reprojection
            f32 WindHistoryValid = 1.0f;
            glm::vec4 BaseColor; // xyz = color, w = the dither's frame (#1533; 0 without a temporal resolve)

            // Octahedral impostor params (issue #433). Consumed only by the
            // Foliage_Impostor shader; zero/ignored on the flat-billboard path.
            glm::vec4 ImpostorParams0{ 0.0f }; // x=framesPerAxis, y=hemi(0/1), z=startDistance, w=transitionBand
            glm::vec4 ImpostorParams1{ 0.0f }; // x=enabled (0/1, 2 with the far level, #2093), y=meshRadius(object space), z=parallaxScale, w=instanced self-prepass draw: 1 depth+normal, 2 depth only (#1840)

            // Authored plant mesh near field (issue #1233).
            //   x = the level this draw is (#2093): 0 the flat card or impostor, 1 the
            //       near mesh, 2 the middle mesh. A mesh and a card are scaled
            //       differently (mesh uniformly by height * scale, card
            //       anisotropically), and one vertex stage serves all three so
            //       the passes cannot drift apart.
            //   y, z = near fade-in band [start, end]. Below `end` the draw is
            //       cut; the mesh's far band and the card's near band are the
            //       same interval, so exactly one of them covers a plant.
            //   w = the far card's normal lane (#1533, FoliageLod::CardNormalLane):
            //       0 for a legacy card; in [1, 2] the card is the layer mesh's bake,
            //       faced to the eye, its normal rising by 2 (w - 1) - 1. On an impostor,
            //       which has its normals in the atlas: half the plant's width as a share of
            //       the card's (#2093), 0 for the whole card.
            glm::vec4 MeshParams{ 0.0f };

            // xyz = the view position the hand-over is measured from, in the
            // SAME render-relative space as the instance pivots (issue #1233).
            //
            // Carried explicitly rather than read from the camera UBO because
            // the shadow pass's camera is the LIGHT: a hand-over keyed on
            // u_CameraPosition there would shadow the card where the lit frame
            // drew the mesh. Every writer fills it with the main view's
            // position, so both passes pick the same shape for a plant.
            //
            // Not the render origin either — that is only the camera when
            // camera-relative rendering is on, and with it off the origin is
            // world zero, which turns the hand-over into a ring around the
            // world origin instead of a radius around the camera. That is
            // exactly what the first attempt did.
            //
            // w = the layer's own FadeStart, for the solid fade (issue #2204).
            // FadeStart above is not it in the shadow pass, whose range can be
            // the shorter caster distance.
            glm::vec4 MeshViewPos{ 0.0f };

            // ── Leaf material (issue #1234) ─────────────────────────────────
            // Read by include/FoliageSurface.glsl, which the forward, deferred
            // and impostor foliage shaders all include — so these three lanes
            // are the whole per-layer vegetation material, in one block, with
            // one meaning.
            //
            //   x — roughness, the authored constant a roughness map multiplies
            //   y — normal-map strength (tangential scale; 0 == geometric N)
            //   z — thickness scale, modulated per pixel by a thickness map
            //   w — WHICH MAPS ARE BOUND, a bitfield (1 normal | 2 roughness |
            //       4 thickness) carried as a float because it is a small exact
            //       integer. Load-bearing: an unbound sampler reads the engine's
            //       typed null, and its black would mean "thickness 0" (a leaf
            //       that never transmits) and "roughness 0" (a mirror leaf) —
            //       both of which look like the feature being broken rather
            //       than simply not authored.
            glm::vec4 LeafSurface{ 0.8f, 1.0f, 0.0f, 0.0f };
            // rgb = transmission tint, w = STRENGTH. Strength 0 is the off
            // switch and the default: the shaders write MaterialKind::Generic
            // and no thickness lane, which is the pre-#1234 behaviour exactly.
            glm::vec4 LeafTransmit{ 0.42f, 0.62f, 0.18f, 0.0f };
            // The lobe's shape: x = distortion, y = power, z = wrap,
            // w = environment scale. See oloFoliageTransmission.
            glm::vec4 LeafLobe{ 0.35f, 4.0f, 0.5f, 0.35f };
            // x = the three-bit G-Buffer PROFILE SLOT this layer's leaf
            // material interned to (FoliageLeafProfileTable). 7 == names no
            // profile. Only the DEFERRED foliage program reads it — it is what
            // that program writes into the RT2 flags lane so the fullscreen
            // lighting pass can look the lobe parameters back up. The forward
            // program has LeafTransmit / LeafLobe in hand and ignores it.
            //
            // y = IS THE GLOBAL IBL BOUND (1/0), z = its intensity. Only the
            // FORWARD programs read these, and they exist because foliage has
            // no Material and therefore no per-material IBL handles: the
            // dispatch binds Renderer3D's global trio explicitly, and a scene
            // with no EnvironmentMap binds nothing at all. Without this flag
            // the shader would sample the engine's typed-null cubemap, read
            // black, and every foliage surface in an IBL-less scene would go
            // dark on its unlit side — which is exactly what replacing the old
            // flat `albedo * 0.3` ambient would otherwise have caused.
            glm::vec4 LeafIds{ 7.0f, 0.0f, 1.0f, 0.0f };
            glm::vec4 WindWeights{ 0.0f };
            glm::vec4 WindDirection{ 0.0f };
            glm::vec4 WindGust{ 0.0f };  // xy = gust strength, frequency; z, w = where the wind ended last frame and ends now (m from that frame's main eye; 0 = nowhere), see ComputeFoliageWindReach
            glm::vec4 WindFlags{ 0.0f }; // xyz=absolute render origin, w=enabled
            // xyz = previous main eye, relative to this frame origin; w = the
            // layer's own ViewDistance, for the solid fade (issue #2204).
            glm::vec4 PrevMeshViewPos{ 0.0f };

            // ── LOD transition + coverage-preserving density (issue #1237) ──
            //
            // Twin of FoliageLod::Params, packed for std140 and decoded by
            // include/FoliageLodTransition.glsl's foliageDensity* helpers.
            // Every field's neutral value is here as the default, so a
            // default-constructed FoliageUBO — which the Render() path and
            // several tests upload — is the pre-#1237 ladder exactly.
            //
            //   LodTransition0 = (FoliageLod::PackFlags, start, end, minFraction)
            //   LodTransition1 = (fadeFraction, maxScale, transitionSpread,
            //                     hysteresis)
            //
            // The flags are a bitfield carried as a float because the block is
            // std140 floats; 0 switches everything off. `transitionSpread` and
            // `hysteresis` are NOT gated by it — they shape the mesh/card and
            // card/impostor hand-overs, which exist whether or not the layer
            // thins, and both are 0 by default so an unauthored layer's
            // hand-over stays the single authored distance it always was.
            glm::vec4 LodTransition0{ 0.0f, 30.0f, 80.0f, 0.25f };
            glm::vec4 LodTransition1{ 0.15f, 2.0f, 0.0f, 0.0f };

            // -- Local interaction bending (issue #1238) --------------------
            //
            //   x - how many of Interactions below are live. ZERO IS THE OFF
            //       SWITCH and the default: the shader returns exactly 0.0
            //       rather than a small number, so a scene with no influence
            //       source renders bit-identically to the pre-#1238 build.
            //   y - the LAYER's response scale, the only per-draw part of the
            //       feature. The influence set itself is global per frame and
            //       read straight from FoliageInteractionField::GetGPUData at
            //       each of the three UBO-fill sites, exactly as the wind
            //       snapshot is - so it cannot ride a draw command and arrive
            //       stale in one pass while another has this frame's.
            //   z - the ceiling on the summed push, in world units. Equals
            //       FoliageInteractionMaximumDisplacement(y), which is what
            //       FoliageBoundsProfile::m_InteractionDisplacement pads the
            //       instance AABB by. The shader clamps to it, so no number of
            //       overlapping actors can push a plant out of its own bound.
            //   w - how far away a plant one metre tall is still drawn (#2093,
            //       FoliageLod::ScreenReach); 0 = no limit. Not interaction: it has
            //       the one lane of this block that was free on every draw.
            glm::vec4 InteractionParams{ 0.0f };
            FoliageInteractionSlot Interactions[kFoliageInteractionSlots]{};

            // Snow in the trees (issue #2165): the published map's frame, copied
            // from the Snow block, and rgb = the crown's snow colour, a = how much
            // of the published canopy load shows. a = 0 is the off switch.
            glm::vec4 SnowMapU{ 0.0f };
            glm::vec4 SnowMapV{ 0.0f };
            glm::vec4 SnowTree{ 0.0f };

            // xyz = the middle of the box the impostor was baked from, in the mesh's own
            // unit-height space (ImpostorAtlas::Center); w = 1 for a layer of stone, where
            // snow settles by slope. Written on every draw, snow or not.
            glm::vec4 ImpostorAnchor{ 0.0f, 0.5f, 0.0f, 0.0f };

            // The near-to-middle hand-over of a layer with a middle mesh (#2093): x = start,
            // y = end, 0 = no middle mesh. The same on every draw of a layer.
            glm::vec4 MiddleBand{ 0.0f };

            static constexpr u32 GetSize()
            {
                return sizeof(FoliageUBO);
            }
        };

        // @brief Shadow mapping UBO for directional (CSM) shadows plus the
        // budgeted local-light shadow ATLAS (issue #435).
        //
        // The old fixed 4-spot / 4-point layout is replaced by a flat array of
        // atlas ENTRIES: a spot light consumes one entry, a point / sphere-area
        // light consumes six consecutive entries (cube faces in +X,-X,+Y,-Y,
        // +Z,-Z order, rendered projectively into atlas sub-rects — no more
        // linear-depth cubemaps). Each entry carries its light-space VP matrix
        // and the UV scale/offset of its tile within the atlas texture. Lights
        // reference their base entry via MultiLightData::Direction.w (UBO path)
        // or the shadow field in the Forward+ GPU light structs (cluster path);
        // -1 means no shadow.
        struct ShadowUBO
        {
            static constexpr u32 MAX_CSM_CASCADES = 4;
            // Entry budget: e.g. 12 shadowed spots + 6 shadowed point lights
            // (6 × 6 = 36 entries) fit simultaneously — far beyond the old
            // fixed 4 + 4 caps. Selection beyond the budget is priority-ranked
            // (see ShadowAtlas.h).
            static constexpr u32 MAX_SHADOW_ATLAS_ENTRIES = 48;

            glm::mat4 DirectionalLightSpaceMatrices[MAX_CSM_CASCADES]; // Light VP per cascade
            glm::vec4 CascadePlaneDistances;                           // View-space far plane per cascade
            // x = CSM constant depth bias in TEXELS of the sampling cascade
            // (issue #1119 - the shader converts it to that cascade's
            // normalized depth), y = receiver normal offset in world metres,
            // z = softness, w = maxShadowDistance.
            glm::vec4 ShadowParams;
            glm::mat4 AtlasEntryMatrices[MAX_SHADOW_ATLAS_ENTRIES];    // Light VP per atlas entry
            glm::vec4 AtlasEntryScaleOffset[MAX_SHADOW_ATLAS_ENTRIES]; // xy = UV scale, zw = UV offset of the entry's atlas tile
            i32 DirectionalShadowEnabled = 0;
            i32 AtlasEntryCount = 0;
            i32 ShadowMapResolution = 0; // CSM map resolution
            i32 AtlasResolution = 0;     // Atlas texture resolution
            i32 CascadeDebugEnabled = 0; // Visualize cascade boundaries
            i32 SoftShadowMode = 0;      // 0 = legacy hardware PCF, 1 = PCSS (contact-hardening)
            // Local-light ATLAS depth bias, in TEXELS of the entry's tile,
            // converted at each receiver by calculateAtlasEntryShadow (#1533;
            // it was the entry's normalized [0,1] depth from #1119, which the
            // perspective made 0.05 d^2 metres). It takes the former Pad1 int
            // rather than growing the block, so the std140 size and every
            // offset after it are unchanged. It is a SEPARATE number from
            // ShadowParams.x: the atlas entries are perspective and the CSM
            // cascades orthographic, so each converts its own.
            // The literal mirrors ShaderConstants::SHADOW_ATLAS_DEPTH_BIAS_TEXELS,
            // which cannot be named here: ShaderConstants.h includes THIS
            // header, not the other way round. ShadowMap::Init/UploadUBO always
            // overwrite it from ShadowSettings::AtlasDepthBiasTexels, which does use the
            // named constant.
            f32 AtlasDepthBiasTexels = 2.0f;
            // The cascades' normal offset, in TEXELS of the cascade sampled,
            // times the sine of the angle to the light (#2215): PBRCommon.glsl's
            // oloCascadeReceiver. Took the former Pad2 int, so no offset moved.
            f32 NormalBiasTexels = 0.0f;

            // Ray-traced shadow technique routing (issue #1056). Which light
            // reads which channel of the RGBA16F mask at
            // TEX_RAY_TRACED_SHADOW; -1 = this channel is unassigned. Indexed
            // BY CHANNEL, not by light: there are at most four channels and
            // there may be MAX_LIGHTS lights, so the shader's inner loop scans
            // four ints rather than the block carrying a per-light lane.
            //
            // Lives in the SHADOW block rather than a new one because the
            // buffer-binding namespace is full (see UBO_RAY_TRACING's comment)
            // and because "which mechanism shadows this light" is exactly what
            // this block is for. Every lighting shader that already reads
            // ShadowData gets the routing for free.
            glm::ivec4 RayTracedShadowLightIndices{ -1, -1, -1, -1 };
            // x = 1 when the mask texture is bound and at least one channel is
            //     assigned; 0 disables the branch entirely (the fallback path).
            // y..w reserved.
            glm::vec4 RayTracedShadowParams{ 0.0f };

            static constexpr u32 GetSize()
            {
                return sizeof(ShadowUBO);
            }
        };

        // std140 layout sanity check for ShadowUBO — mirrors the GLSL `ShadowData`
        // block at binding 6 (GetShadowUBOLayout). A mismatch means the C++ struct
        // drifted from the shader. Expected size:
        //   4*mat4 (256) + 2*vec4 (32) + 48*mat4 (3072) + 48*vec4 (768) + 8*int (32)
        //   + ivec4 (16) + vec4 (16)  [ray-traced routing, #1056]              = 4192 B.
        // Comfortably under the GL 4.6 16 KB minimum UBO size.
        static_assert(sizeof(ShadowUBO) % 16 == 0, "ShadowUBO must be 16-byte aligned for std140");
        static_assert(sizeof(ShadowUBO) == 4192, "ShadowUBO std140 size drifted from GLSL expectation (4192 B)");

        // @brief Hybrid ray-traced shadow parameters (issue #1056), uploaded at
        // UBO_RAY_TRACING (65). GLSL twin: the RayTracingShadowParams block
        // declared identically by RayTracedShadow.glsl, RayTracedShadowResolve.glsl
        // and RayTracedShadowFilter.glsl — one upload feeds all three draws.
        //
        // IT SHARES BINDING 65 WITH RayTracingProbe.comp's OWN BLOCK, and that
        // is the design, not an accident. #978 took the last free buffer binding
        // in the engine (see UBO_RAY_TRACING's comment).
        //
        // WHAT MAKES THE SHARING SAFE IS THE REBIND, NOT A CLAIM ABOUT WHEN THE
        // PROBE RUNS. This comment used to say the probe "never runs inside a
        // rendered frame" and that the two blocks are therefore never live
        // together. #607 falsified that: RayTracingScenePass now dispatches the
        // probe INSIDE the frame, right after its build->read barrier, because
        // that is the only point where the acceleration structures are known
        // built. So the rule is simply that EVERY owner of 65 rebinds its own
        // buffer immediately before its own dispatch — which RayTracedShadowPass,
        // RayTracedReflectionPass and RayTracingProbe::Dispatch each do. An
        // owner that skipped the rebind would read whichever block was written
        // last, and that has nothing to do with frame boundaries. The
        // within-shader rule still holds: 65 is also TEX_VSM_PHYSICAL, and none
        // of these shaders declares a VSM sampler.
        //
        // The TLAS travels as a DEVICE ADDRESS rather than a descriptor —
        // accelerationStructureEXT(uvec2) converts one directly — which is why
        // a pass that reads an acceleration structure, scene depth, the
        // G-Buffer normal and a blue-noise tile still costs exactly one buffer
        // binding.
        struct RayTracingShadowUBO
        {
            glm::mat4 InvView;       //   0 — view -> world, for the world position the ray starts at
            glm::mat4 InvProjection; //  64 — clip -> view, for the depth reconstruction
            glm::mat4 View;          // 128
            // One row per mask channel. xyz = the world direction TOWARD the
            // light (directional) or the light's world POSITION (punctual);
            // w = 0 none, 1 directional, 2 punctual.
            glm::vec4 LightVectors[4]; // 192
            // Per channel: x = tan(angular radius) for a directional light or
            // the emitter radius in metres for a punctual one, y = range,
            // zw reserved.
            glm::vec4 LightShapes[4];                // 256
            glm::uvec4 TlasAddressAndCounts;         // 320 — xy = TLAS device address, z = active channels, w = frame index
            glm::vec4 RayParams;                     // 336 — x = raysPerPixel, y = maxRayDistance, z = normalBias, w reserved
            glm::vec4 ScreenParams;                  // 352 — x = width, y = height, z = 1/width, w = 1/height
            glm::vec4 TemporalParams;                // 368 — x = feedback, y = hasVelocity, z = historyUsable, w = clipGamma
            glm::vec4 FilterParams;                  // 384 — x = spatialRadiusPixels, y = spatialEnabled, zw reserved
            glm::uvec4 InstanceAndGeometryAddresses; // 400 — xy instances, zw geometries (command-ordered snapshots)
            glm::uvec4 MaterialAndHeapAddresses;     // 416 — xy canonical materials, zw raster material heap
            glm::uvec4 SceneSlotCountsAndSampler;    // 432 — xyz scene slots, w sampler heap offset

            static constexpr u32 GetSize()
            {
                return sizeof(RayTracingShadowUBO);
            }
        };
        static_assert(sizeof(RayTracingShadowUBO) % 16 == 0,
                      "RayTracingShadowUBO must be 16-byte aligned for std140");
        static_assert(sizeof(RayTracingShadowUBO) == 448,
                      "RayTracingShadowUBO std140 size drifted from the GLSL RayTracingShadowParams block (448 B)");

        // @brief Ray-query reflection tier parameters (issue #1057), uploaded at
        // UBO_RAY_TRACING (65). GLSL twin: the RayTracingReflectionParams block
        // in RayTracedReflection.glsl.
        //
        // IT SHARES BINDING 65 with RayTracingShadowParams and
        // RayTracingProbe.comp's block, which is this engine's established idiom
        // rather than an oversight: the buffer-binding namespace has been full
        // since #978, each owner rebinds its own buffer before its own draws,
        // and no shader declares two of the three blocks. The within-shader rule
        // still holds — 65 is also TEX_VSM_PHYSICAL, and RayTracedReflection.glsl
        // declares no VSM sampler.
        //
        // The TLAS travels as a DEVICE ADDRESS (GL_EXT_buffer_reference) rather
        // than a descriptor, so it costs no binding at all. The three GPU Scene
        // tables are read from their CANONICAL SSBO bindings (15/16/17) instead
        // of by address: a table is refilled by a CPU SetData every frame, and a
        // mid-frame SetData snapshots into the frame arena, so a draw resolving
        // the PERSISTENT device address would read the pre-snapshot records.
        // Only the SLOT COUNTS travel here, for the bounds checks.
        struct RayTracingReflectionUBO
        {
            glm::mat4 InvProjection;                  //   0 — clip -> view, for the depth reconstruction
            glm::mat4 InvView;                        //  64 — view -> world, where the ray starts
            glm::mat4 View;                           // 128
            glm::uvec4 TlasAddress;                   // 192 — xy = TLAS device address, z = instance mask, w = frame index
            glm::uvec4 SlotCounts;                    // 208 — x = instance slots, y = geometry slots, z = material slots, w = pad
            glm::vec4 SunDirection;                   // 224 — xyz = world direction TOWARD the sun, w = 1 when a sun exists
            glm::vec4 SunColor;                       // 240 — rgb = radiance, a unused
            glm::vec4 RayParams;                      // 256 — x = maxRayDistance, y = normalBias, z = intensity, w = traceShadowRay
            glm::vec4 RoughnessGate;                  // 272 — x = gateStart, y = gateEnd, z = skyAmbientLod, w = maxPrefilterLod
            glm::vec4 ScreenParams;                   // 288 — x = width, y = height, z = 1/width, w = 1/height
            glm::vec4 Flags;                          // 304 — x = tierDebugView (0/1), yzw pad
            glm::uvec4 MaterialHeapAddressAndSampler; // 320 — xy address, z count, w sampler heap offset

            static constexpr u32 GetSize()
            {
                return sizeof(RayTracingReflectionUBO);
            }
        };
        static_assert(sizeof(RayTracingReflectionUBO) % 16 == 0,
                      "RayTracingReflectionUBO must be 16-byte aligned for std140");
        static_assert(sizeof(RayTracingReflectionUBO) == 336,
                      "RayTracingReflectionUBO std140 size drifted from the GLSL RayTracingReflectionParams block (336 B)");

        // @brief GPU reference path tracer parameters (issue #1055), uploaded at
        // UBO_RAY_TRACING (65). GLSL twin: the RayTracingPathTracerParams block
        // in GpuPathTracer.glsl.
        //
        // The fourth block on binding 65, under the same rules as the other
        // three: the pass rebinds its own buffer before its own draw, and the
        // shader declares no VSM sampler (65 is also TEX_VSM_PHYSICAL).
        //
        // Two device addresses travel here — the TLAS and the pass-owned
        // emissive-triangle table, which has no binding slot to live in — and
        // the GPU Scene tables come from their canonical SSBO bindings, for the
        // reason RayTracingReflectionUBO's note gives. InvViewProjection is
        // inverse(P * V) in the engine's GL clip convention, deliberately not
        // the backend-adjusted inverse: the shader derives its primary rays
        // from the CPU film's pixel index, not from a backend texture
        // coordinate, so the CPU reference camera's matrix is the right one on
        // both backends (GpuPathTracer.glsl's GenerateRay).
        // ReSTIR DI (issue #1140, #979 Phase 3) — the block all FOUR reservoir
        // draws share, so one upload feeds the chain. Mirrors the GLSL
        // ReSTIRDIParams block in include/ReSTIRDIParams.glsl at
        // UBO_RAY_TRACING (65); ReSTIRDIContractTest pins the size and the
        // lane meanings.
        //
        // It sits on binding 65 with the path tracer's and the shadow tier's
        // blocks because UBO_TERRAIN_BRUSH (83) is the last engine binding and
        // UBO_BINDING_LIMIT (84) is the GL 4.6 guaranteed floor: there is no
        // free binding to take, so the per-dispatch refill (#691) is a
        // requirement rather than a style choice.
        struct ReSTIRDIUBO
        {
            // NO PrevViewProjection. There was one, at offset 192, described as
            // "the temporal draw's reprojection fallback" — and no ReSTIR shader
            // ever read it. Sixty-four bytes of dead uniform on the LAST FREE
            // UBO binding in the engine, plus a comment promising a fallback
            // that did not exist, which is worse than the bytes: the temporal
            // draw depends on the G-Buffer velocity plane and nothing else, and
            // it is gated on that plane being present (see historyUsable in
            // ReSTIRDIPass::Execute) rather than quietly reprojecting some other
            // way.
            glm::mat4 InvView;              //   0 — view -> render-relative world
            glm::mat4 InvProjection;        //  64 — clip -> view, for the depth reconstruction
            glm::mat4 View;                 // 128
            glm::uvec4 TlasAddressAndFrame; // 192 — xy = TLAS device address, z = instance mask, w = frame index
            glm::uvec4 SlotCounts;          // 208 — x = instances, y = geometries, z = materials, w = light slots (a bound, not a count)
            glm::uvec4 EmissiveTable;       // 224 — xy = table address, z = triangle count, w = OLO_RESTIR_FLAG_*
            glm::uvec4 MaterialTable;       // 240 — xy = table address, z = record count, w = sampler heap offset
            glm::uvec4 ResamplingCounts;    // 256 — x = initial candidates, y = spatial neighbours, z = pass index, w = bias mode
            glm::vec4 ReuseParams;          // 272 — x = temporal M cap, y = spatial radius px, z = ray epsilon, w = normal bias
            glm::vec4 EstimatorParams;      // 288 — x = emissive area pdf, y = max ray distance, z = radiance clamp, w = debug view
            glm::vec4 ScreenParams;         // 304 — x = width, y = height, z = 1/width, w = 1/height
            glm::uvec4 LightList;           // 320 — GPUScene::GetLiveLightListLane (#1897): xy = live light list address, z = reachable, w = past the bound

            static constexpr u32 GetSize()
            {
                return sizeof(ReSTIRDIUBO);
            }
        };
        static_assert(sizeof(ReSTIRDIUBO) % 16 == 0, "ReSTIRDIUBO must be 16-byte aligned for std140");
        static_assert(sizeof(ReSTIRDIUBO) == 336,
                      "ReSTIRDIUBO std140 size drifted from the GLSL ReSTIRDIParams block (336 B)");

        // ReSTIR GI (issue #1169, #979 Phase 3, second half) — the block all
        // FOUR reservoir draws share, mirroring the GLSL ReSTIRGIParams block in
        // include/ReSTIRGIParams.glsl at UBO_RAY_TRACING (65).
        // ReSTIRGIContractTest pins the size and the lane meanings.
        //
        // Its own block rather than an extension of the DI one: the two tiers
        // never run in the same draw, they refill binding 65 per dispatch (#691),
        // and a shared block would have to carry both tiers' lanes in every
        // upload — including GI's two extra matrices, which DI deliberately does
        // not have.
        struct ReSTIRGIUBO
        {
            glm::mat4 InvView;       //   0 — view -> render-relative world
            glm::mat4 InvProjection; //  64 — clip -> view, for the depth reconstruction
            glm::mat4 View;          // 128
            // THE PREVIOUS FRAME'S RECONSTRUCTION, and the reason GI carries one
            // where ReSTIRDIUBO explicitly refuses to. DI's was dead: declared,
            // never read, deleted. These two are READ by the temporal draw on
            // every frame that reuses history, to reconstruct last frame's
            // SHADING POINT for the reconnection Jacobian — which DI is licensed
            // to treat as exactly 1 and GI is not, because GI's sample vertex can
            // be centimetres away and dDestSq is in the denominator
            // (docs/design/restir-gi-reconnection-shift.md §6.3). If a change
            // ever makes them dead, delete them the way #1140 deleted DI's.
            glm::mat4 PrevInvView;          // 192
            glm::mat4 PrevInvProjection;    // 256
            glm::uvec4 TlasAddressAndFrame; // 320 — xy = TLAS device address, z = instance mask, w = frame index
            glm::uvec4 SlotCounts;          // 336 — x = instances, y = geometries, z = materials, w = light slots (a bound, not a count)
            glm::uvec4 EmissiveTable;       // 352 — xy = table address, z = triangle count, w = OLO_RESTIR_GI_FLAG_*
            glm::uvec4 MaterialTable;       // 368 — xy = table address, z = record count, w = sampler heap offset
            glm::uvec4 ResamplingCounts;    // 384 — x = initial candidates, y = spatial neighbours, z = pass index, w = bias mode
            glm::vec4 ReuseParams;          // 400 — x = temporal M cap, y = spatial radius px, z = ray epsilon, w = normal bias
            glm::vec4 EstimatorParams;      // 416 — x = emissive area pdf, y = max bounce distance, z = radiance clamp, w = debug view
            glm::vec4 GIParams;             // 432 — x = min reconnection distance, y = max sample age, z = glossy roughness, w = reserved
            glm::vec4 Environment;          // 448 — rgb = uniform environment radiance, a = environment cube intensity
            glm::vec4 PrevOriginDelta;      // 464 — xyz = previous render origin — this frame's (issue #429)
            glm::vec4 ScreenParams;         // 480 — x = width, y = height, z = 1/width, w = 1/height
            glm::uvec4 LightList;           // 496 — GPUScene::GetLiveLightListLane (#1897): xy = live light list address, z = reachable, w = past the bound

            static constexpr u32 GetSize()
            {
                return sizeof(ReSTIRGIUBO);
            }
        };
        static_assert(sizeof(ReSTIRGIUBO) % 16 == 0, "ReSTIRGIUBO must be 16-byte aligned for std140");
        static_assert(sizeof(ReSTIRGIUBO) == 512,
                      "ReSTIRGIUBO std140 size drifted from the GLSL ReSTIRGIParams block (512 B)");

        struct RayTracingPathTracerUBO
        {
            glm::mat4 InvViewProjection; //   0 — clip -> render-relative world, GL clip convention
            glm::vec4 CameraPosition;    //  64 — xyz render-relative eye, w unused
            glm::uvec4 TlasAddress;      //  80 — xy = TLAS device address, z = instance mask, w = sampler seed
            glm::uvec4 SlotCounts;       //  96 — x = instance, y = geometry, z = material, w = light slots (a bound, not a count)
            glm::uvec4 EmissiveTable;    // 112 — xy = table device address, z = triangle count, w = flags
            glm::uvec4 PathParams;       // 128 — x = max bounces, y = RR start, z = samples/frame, w = max samples
            glm::vec4 RayParams;         // 144 — x = ray epsilon, y = radiance clamp, z = max ray distance, w = env cube intensity
            glm::vec4 Environment;       // 160 — rgb = uniform environment radiance, a = emissive area pdf
            glm::vec4 ScreenParams;      // 176 — x = width, y = height, z = 1/width, w = 1/height
            glm::vec4 DebugParams;       // 192 — x = debug view, y = sample-count scale, z = variance scale, w pad
            glm::uvec4 MaterialTable;    // 208 — xy = material texture table device address, z = record count, w = sampler heap index
            glm::uvec4 LightList;        // 224 — GPUScene::GetLiveLightListLane (#1897): xy = live light list address, z = reachable, w = past the bound

            static constexpr u32 GetSize()
            {
                return sizeof(RayTracingPathTracerUBO);
            }
        };
        static_assert(sizeof(RayTracingPathTracerUBO) % 16 == 0,
                      "RayTracingPathTracerUBO must be 16-byte aligned for std140");
        static_assert(sizeof(RayTracingPathTracerUBO) == 240,
                      "RayTracingPathTracerUBO std140 size drifted from the GLSL RayTracingPathTracerParams block (240 B)");

        // @brief Decal projection parameters
        struct DecalUBO
        {
            glm::mat4 InverseDecalTransform;
            glm::mat4 InverseViewProjection; // Precomputed on CPU to avoid per-fragment inverse()
            glm::vec4 DecalColor;
            glm::vec4 DecalParams;          // x = fadeDistance, y = normalAngleThreshold, z = receiver query, w = class pattern spacing
            glm::ivec4 DecalReceiver{ -1 }; // x = the one entity it covers, y = the plants it leaves out, -1 = no such rule

            static constexpr u32 GetSize()
            {
                return sizeof(DecalUBO);
            }
        };
        // @brief Light probe volume parameters for indirect diffuse GI
        struct LightProbeVolumeUBO
        {
            glm::vec4 BoundsMin;       // xyz = min corner, w = unused
            glm::vec4 BoundsMax;       // xyz = max corner, w = unused
            glm::ivec4 GridDimensions; // xyz = probe count per axis, w = total probe count
            glm::vec4 ProbeSpacing;    // xyz = spacing per axis, w = unused
            i32 Enabled;               // 1 = probes active, 0 = disabled
            f32 Intensity;             // Global intensity multiplier
            i32 Pad0 = 0;
            i32 Pad1 = 0;

            static constexpr u32 GetSize()
            {
                return sizeof(LightProbeVolumeUBO);
            }
        };

        // @brief Scene lightmap parameters (binding 1, issue #439).
        //
        // Mirrors the `LightmapData` std140 block in
        // OloEditor/assets/shaders/include/LightmapSampling.glsl. Uploaded when a
        // scene's baked lightmap is resolved (valid, non-stale) and disabled
        // otherwise — a stale bake must never be sampled, so Enabled == 0 is the
        // staleness kill switch. Per-draw atlas regions travel per-instance in
        // InstanceData::LightmapScaleOffset, not here.
        struct LightmapUBO
        {
            i32 Enabled;   // 1 = atlas bound and bake key matches the live scene
            f32 Intensity; // global baked-GI intensity multiplier
            f32 TexelSize; // 1.0 / atlas dimension (square atlas), for dilation-aware sampling
            i32 Pad0 = 0;

            static constexpr u32 GetSize()
            {
                return sizeof(LightmapUBO);
            }
        };
        // @brief Realtime DDGI probe volume parameters (binding 51, issue #632).
        //
        // Mirrors the `DDGIVolume` std140 block in
        // OloEditor/assets/shaders/include/DDGICommon.glsl. Uploaded every
        // frame while a Realtime/Hybrid LightProbeVolumeComponent is active
        // (bounds are render-origin-relative per issue #429, so a dirty-flag
        // gate would go stale when the origin rebases). Atlas tile sizes
        // (irradiance 6+2, visibility 14+2) are compile-time constants shared
        // via Renderer/DDGI/DDGICommon.h, not UBO fields.
        struct DDGIVolumeUBO
        {
            glm::vec4 BoundsMin;       // xyz = min corner (render-origin-relative), w = unused
            glm::vec4 BoundsMax;       // xyz = max corner (render-origin-relative), w = unused
            glm::ivec4 GridDimensions; // xyz = probe count per axis, w = total probe count
            glm::vec4 ProbeSpacing;    // xyz = per-axis spacing (extent/(res-1)), w = min axial spacing
            i32 Enabled;               // 1 = DDGI atlases valid and sampling active
            f32 Intensity;             // global intensity multiplier (component m_Intensity)
            f32 Hysteresis;            // temporal EMA history weight [0, 0.98]
            f32 SelfShadowBias;        // sampler bias scale (JCGT 2021 form), default 0.3
            i32 HitCacheTexels;        // per-probe hit-cache octahedral resolution (8/16/32)
            i32 FrameIndex;            // monotonically increasing DDGI update counter
            f32 HybridBlend;           // 0 = baked SH only .. 1 = DDGI only (Hybrid coverage ramp)
            f32 EnergyConservation;    // bounce-feedback albedo clamp, default 0.9
            f32 MaxRayDistance;        // cascade 0 visibility distance clamp = 1.5 * |ProbeSpacing.xyz|
            f32 BounceMarginScale;     // infinite-bounce gather margin, in probe spacings (#751)
            // --- Issue #707: cascades, sparsity, variable update rate ---
            i32 CascadeCount = 1;       // >= 1; 1 == the authored single-volume path
            f32 CascadeBlendBand = 0.f; // fraction of the half-extent; 0 == hard bounds (authored path)
            i32 UpdateRateDivisor = 1;  // relight 1-in-N probes per frame
            i32 RequestLifetime = 0;    // frames a sparsity request keeps a probe live
            i32 SparsityEnabled = 0;    // 0 = every probe is live (authored path)
            i32 Pad0 = 0;

            // Per-cascade lattice description; index 0 is the FINEST cascade.
            // Fixed-size because the block is a UBO — mirrors
            // DDGI::kMaxCascades and DDGI_MAX_CASCADES in DDGICommon.glsl, and
            // all three must move together.
            static constexpr u32 MaxCascades = 8;
            glm::vec4 CascadeOrigin[MaxCascades]{};   // xyz = render-relative world pos of lattice (0,0,0), w = max ray distance
            glm::vec4 CascadeSpacing[MaxCascades]{};  // xyz = per-axis spacing, w = min axial spacing
            glm::ivec4 CascadeLattice[MaxCascades]{}; // xyz = lattice coord stored at the window's low corner

            static constexpr u32 GetSize()
            {
                return sizeof(DDGIVolumeUBO);
            }
        };
        static_assert(sizeof(DDGIVolumeUBO) % 16 == 0, "DDGIVolumeUBO must be 16-byte aligned for std140");
        static_assert(sizeof(DDGIVolumeUBO) == 512, "DDGIVolumeUBO std140 size drifted from GLSL expectation (512 B)");
        // Still a UBO, comfortably: 512 B against the 16 KB block ceiling. The
        // cascade arrays are what make #707 cost ZERO new binding slots — the
        // engine has exactly one UBO slot left (UBO_BINDING_LIMIT = 83), and
        // spending it on a second DDGI block would have been the wrong trade.
        static_assert(sizeof(DDGIVolumeUBO) <= 16384, "DDGIVolumeUBO must stay under the 16 KB UBO block limit");

        // @brief DDGI pass-local per-draw / per-dispatch data (binding 7,
        // UBO_USER_0). Mirrors the `DDGIPassData` std140 block declared ONCE in
        // OloEditor/assets/shaders/include/DDGIPassData.glsl.
        //
        // Lives here rather than inside DDGIProbeUpdatePass.cpp (where it was
        // until issue #707) for one reason: ShaderUBOSizeConsistencyTest can
        // only guard a block whose C++ twin it can name, and an unlisted block
        // is SKIPPED rather than failed. The block grew from 160 to 400 bytes
        // for the compute stages and is now read by five shaders, which is
        // exactly the shape that drifts.
        //
        // UBO_USER_0 is a PASS-LOCAL slot — the DDGI pass owns it for its own
        // draws and dispatches and the post-process chain refills it later in
        // the frame, so this consumes no new binding.
        struct DDGIPassDataUBO
        {
            glm::mat4 Model;                                    //   0 — capture: render-relative model matrix
            glm::mat4 NormalMatrix;                             //  64 — capture: transpose(inverse(model))
            glm::vec4 BaseColor;                                // 128 — capture: material base color factor
            glm::vec4 ProbePosition;                            // 144 — xyz = render-relative probe pos, w = GLOBAL probe index
            glm::mat4 InvViewProjection;                        // 160 — PREVIOUS frame's WORLD inverse view-projection
            glm::vec4 RenderOrigin;                             // 224 — xyz = render origin (world), w = camera seed radius
            glm::vec4 CameraPosRel;                             // 240 — xyz = render-relative camera position
            glm::ivec4 ComputeParams;                           // 256 — x = total probes, y/z = screen size, w = flags
            glm::ivec4 PrevLattice[DDGIVolumeUBO::MaxCascades]; // 272 — previous per-cascade lattice min

            static constexpr u32 GetSize()
            {
                return sizeof(DDGIPassDataUBO);
            }
        };
        static_assert(sizeof(DDGIPassDataUBO) % 16 == 0, "DDGIPassDataUBO must be 16-byte aligned for std140");
        static_assert(sizeof(DDGIPassDataUBO) == 400, "DDGIPassDataUBO std140 size drifted from GLSL expectation (400 B)");

        // @brief The batched DDGI relocation dispatch's capture set (issue #846).
        // Mirrors the `DDGIRelocateParams` std140 block in
        // OloEditor/assets/shaders/include/DDGIRelocateParams.glsl.
        //
        // A BLOCK OF ITS OWN, on the same pass-local binding as DDGIPassDataUBO,
        // rather than three more fields inside it. DDGIPassData is re-uploaded
        // once per caster per cube face per captured probe by
        // DDGIProbeUpdatePass::CaptureProbe; this array is 1 KB and is read by
        // exactly one dispatch per frame, so carrying it there would multiply
        // every one of those capture uploads by ~3.5x — and on the Vulkan
        // backend each upload is a fresh frame-arena push, which is how a DDGI
        // frame exhausts the arena and starts dropping draws with nothing in
        // the log (issue #1185's shape).
        //
        // UBO_USER_0 is pass-local and its occupant refills it immediately
        // before its own work, so this costs no binding: DDGIPassData, VRCS
        // ShadingRateParams and this block share the slot at three sizes.
        struct DDGIRelocateParamsUBO
        {
            // Fixed-size because the block is a UBO. A capture set longer than
            // this is dispatched in consecutive chunks rather than truncated —
            // see DDGIProbeUpdatePass::RelocateProbesGPU. 64 entries covers the
            // largest budget the editor slider, the scene YAML clamp and the Lua
            // setter all stop at.
            static constexpr u32 MaxRelocationBatch = 64;

            // One entry per work group: .x = global probe index, .y = 1 when
            // this capture is a periodic refresh of an already-placed probe (the
            // flag that used to be DDGI_PASS_FLAG_REFRESH_CAPTURE in
            // DDGIPassDataUBO::ComputeParams.w, which could only describe a
            // whole dispatch). Entries past the dispatch's group count are
            // neither written nor read.
            glm::ivec4 CaptureSet[MaxRelocationBatch]{}; // 0

            static constexpr u32 GetSize()
            {
                return sizeof(DDGIRelocateParamsUBO);
            }
        };
        static_assert(sizeof(DDGIRelocateParamsUBO) % 16 == 0, "DDGIRelocateParamsUBO must be 16-byte aligned for std140");
        static_assert(sizeof(DDGIRelocateParamsUBO) == 1024, "DDGIRelocateParamsUBO std140 size drifted from GLSL expectation (1024 B)");
        static_assert(sizeof(DDGIRelocateParamsUBO) <= 16384, "DDGIRelocateParamsUBO must stay under the 16 KB UBO block limit");
        // @brief Water surface rendering parameters
        struct WaterUBO
        {
            glm::vec4 WaveParams;            // x = Time, y = WaveSpeed, z = WaveAmplitude, w = WaveFrequency
            glm::vec4 WaveDir0;              // xy = direction0, z = steepness0, w = wavelength0
            glm::vec4 WaveDir1;              // xy = direction1, z = steepness1, w = wavelength1
            glm::vec4 WaterColor;            // rgb = shallow color, a = Transparency
            glm::vec4 WaterDeepColor;        // rgb = deep color,    a = Reflectivity
            glm::vec4 VisualParams;          // x = FresnelPower, y = SpecularIntensity, z = NormalMapTiling, w = NoiseIntensity
            glm::vec4 NormalMapScroll;       // xy = scroll0 dir, zw = scroll1 dir (scrolled by time * speed)
            glm::vec4 NormalMapSpeed;        // x = speed0, y = speed1, z = PrevTime (for Gerstner reprojection), w = renderFromBelow (1=on)
            glm::vec4 LightDirection;        // xyz = directional light dir (normalized), w = unused
            glm::vec4 ScreenParams;          // x = width, y = height, z = 1/width, w = 1/height
            glm::vec4 DepthRefractionParams; // x = depthSofteningDist, y = refractionDistortion, z = refractionHeightFactor, w = unused
            glm::vec4 RefractionColor;       // rgb = underwater tint, w = unused
            glm::vec4 FoamParams;            // x = foamHeightStart, y = foamFadeDistance, z = foamTiling, w = foamBrightness
            glm::vec4 FoamParams2;           // x = foamAngleExponent, y = shorelineFoamPower, z = sssIntensity, w = vertexSpacing (#943)
            glm::vec4 SSSColor;              // rgb = subsurface scattering color, w = foamCoverage (#943)
            glm::vec4 SSRParams;             // x = maxSteps (0=disabled), y = stepSize, z = maxDistance, w = thickness
            glm::vec4 TessParams;            // x = tessellationFactor (0=disabled), y = minTessDistance, z = maxTessDistance, w = frustumCullEnable (1=on, 0=off)
            glm::vec4 FFTParams;             // x = cascade count (0=Gerstner), y = 1/L0 (broad tile UV scale), z = heightScale, w = horizontalScale
            // FFT ocean cascades (issue #969). Packed by
            // Ocean::PackCascadeShaderParams from the CascadePreset the field
            // was actually built for — never re-derived here, or the shader
            // ends up sampling tiles the spectra were not generated on.
            //
            // x = 1 / L1 (mid tile), y = 1 / L2 (fine tile),
            // z = cos, w = sin of the mid cascade's sampling-domain rotation.
            //
            // FFTParams.x above carries the cascade COUNT rather than a 0/1
            // flag; 1 is the single-cascade fallback, so every existing
            // `> 0.5` test still reads as "the FFT ocean is on".
            glm::vec4 FFTCascadeParams;
            // Boat / actor wake foam field (issue #967). The world-anchored,
            // toroidally stored disturbance field produced by
            // WaterDisturbanceSystem, sampled ON TOP of the procedural,
            // shoreline and Jacobian foam above — it never replaces them.
            //
            // xy = the field window's world-XZ centre (for the edge fade),
            // z  = 1 / fieldExtentMetres (the REPEAT-wrap UV scale),
            // w  = intensity. w <= 0 IS the disabled state; there is no separate
            //      enable flag, so a frame in which the compute did not run
            //      cannot leave a stale field showing.
            // Mirrors WaterDisturbance::kInvFieldExtentMetres / WindowCentreWorld.
            glm::vec4 WakeFieldParams;
            // x = wake fade start (m), y = wake fade end (m),
            // z = edge-fade start as a normalised half-extent
            //     (WaterDisturbance::kEdgeFadeStart), w = unused.
            //
            // The wake carries its OWN distance fade rather than reusing the
            // crest-foam one, and a much longer one. That fade exists because
            // procedural whitecaps compress toward the horizon into a white
            // wash (#943); a wake is a low-frequency, world-anchored, properly
            // filtered signal with no such failure mode, and fading it out at
            // 45 m would delete the trail behind the boat under any chase
            // camera — which is the whole feature.
            glm::vec4 WakeFieldParams2;

            // Boat / actor wake SHAPE (issue #968). The analytic height + hull
            // suppression the water stages evaluate through
            // include/WaterWakeCommon.glsl, and the CPU twin
            // WaterWake::Evaluate that buoyancy floats on.
            //
            // x = live hull count, y = height scale (<= 0 disables the height
            // AND the hull flatten), z/w reserved.
            //
            // Mirrors WaterWakeSystem::GetHullCount / GetRenderHeightScale.
            glm::vec4 WakeShapeParams;
            // Shore wave deformation (issue #1033). The seabed depth field's
            // window, and the two knobs the surf zone is authored with. The
            // encoding contract, and every relation these drive, live in
            // Renderer/Water/WaterShoreDepth.h; the GLSL evaluator is
            // include/WaterShoreCommon.glsl.
            //
            // xy = window centre (world XZ), z = 1 / window extent in metres,
            // w  = enable. w <= 0 IS the disabled state — read from the service
            //      here rather than carried per-surface, for the same reason the
            //      wake field is, so a frame whose bake did not run cannot show
            //      a stale field.
            glm::vec4 ShoreParams;
            // x = breaker index (the a/h limit; WaterShore::kBreakerIndex is the
            //     physical 0.39), y = breaking-foam gain,
            // z = breaker-foam fade start (m), w = fade end (m).
            //
            // The foam fade is the breaker band's OWN, deliberately far longer
            // than the 12-45 m crest-foam fade it would otherwise inherit: that
            // fade exists because procedural whitecaps compress toward the
            // horizon into a white wash (#943), and surf on a beach is exactly
            // the signal you are meant to see from a boat well offshore.
            glm::vec4 ShoreParams2;
            // Rain-impact ripples (issue #1034, §7.3). The procedural,
            // world-anchored ring field evaluated by
            // include/WaterRainCommon.glsl; the contract, and every constant it
            // is built from, live in Renderer/Water/WaterRainRipples.h.
            //
            // x = strength (artist gain x live precipitation intensity),
            // y = density (fraction of cells that fire per cycle),
            // z = cell size in metres, w = unused.
            //
            // x <= 0 IS the disabled state, and the shader returns on it BEFORE
            // walking the 3x3 cell neighbourhood — which is what makes "no cost
            // when rain is off" structural rather than a multiply by zero.
            // Read from WaterRainRippleSystem rather than carried per-surface,
            // for the same reason the wake and shore blocks above are: whether
            // it is raining is a property of the SCENE, not of a water tile.
            glm::vec4 RainRippleParams;
            // x = ripple fade start (m), y = ripple fade end (m), z/w unused.
            //
            // Its OWN fade, much shorter than the wake's: the ripple cell grid
            // is sub-metre, so it is undersampled long before the horizon and
            // has to be DROPPED rather than filtered
            // (docs/agent-rules/water-shading-nyquist.md §3).
            glm::vec4 RainRippleParams2;
            // Advected foam field (issue #1034, §2.2). The .g channel of the
            // SAME world-anchored disturbance texture WakeFieldParams above
            // describes — same window, same lattice, same edge fade
            // (WakeFieldParams2.z), different channel. The contract is
            // Renderer/Water/WaterFoam.h.
            //
            // xy = window centre (world XZ), z = 1 / field extent,
            // w  = intensity. w <= 0 IS the disabled state.
            //
            // It carries its OWN copy of the window rather than reusing
            // WakeFieldParams because the two features gate independently: a
            // scene can advect open-ocean whitecaps with no boat in it, and
            // WakeFieldParams reports all-zero in exactly that case.
            glm::vec4 FoamFieldParams;
            // The packed hull records. Layout is WaterWake.h's, verbatim; a
            // flat vec4 array because its std140 stride is exactly 16 bytes on
            // every implementation, with no padding rule to get wrong.
            //
            // In WaterUBO rather than a block of its own because the engine has
            // exactly ONE UBO binding left below UBO_BINDING_LIMIT and this is
            // not what to spend it on. Water is single-instance by design, so
            // the block is uploaded once per water draw regardless of size.
            glm::vec4 WakeHulls[WaterWake::kHullVec4Count];

            // Projected grid (issue #1035, water-ocean.md §4.1). The contract,
            // and the census that chose this scheme over gradient-adaptive
            // tessellation, are Renderer/Water/WaterSurfaceLod.h; the evaluator
            // is waterProjectGridVertex() in include/WaterVertexStage.glsl.
            //
            // Appended AFTER the hull array rather than slotted in beside
            // TessParams: every one of the five water shader files declares this
            // block verbatim, and appending is the only edit that cannot
            // silently re-align the 80-vec4 array in one of them.
            //
            // x = enable. x <= 0 IS the disabled state and the whole feature
            //     then costs one compare in the vertex stage;
            // y = the NDC x MINIMUM of the rectangle the grid is laid out over
            //     (WaterSurfaceLod::ComputeNdcBounds), z = its NEAR y edge. Not
            //     a min/max pair: which y edge is near depends on the backend's
            //     NDC convention and is decided by geometry, and the vertex
            //     stage maps v = 1 onto it to keep the mesh winding
            //     front-facing. The rectangle is not the screen: it stops
            //     short of the sky and extends PAST the near edge by however
            //     far a crest can move a vertex there;
            // w = band-limit spacing per metre of ray distance
            //     (WaterSurfaceLod::SpacingPerMetre): one ON-SCREEN grid step
            //     of view angle. Not one step of the whole rectangle: since
            //     issue #1217 the skirt rows are compressed into a fixed share
            //     of each axis, so the rectangle's average step describes no
            //     row. The vertex stage scales this by the vertex's OWN step
            //     ratio -- 1 everywhere on screen, larger in a compressed skirt
            //     -- before multiplying by the ray distance, so a vertex t
            //     metres out on screen is sampled ~w*t metres apart and a skirt
            //     vertex proportionally coarser.
            //     The rim radius a missed ray is pushed to is derived in-shader
            //     from ProjectedGridParams2.xy and the model matrix.
            glm::vec4 ProjectedGridParams;
            // xy = the surface's LOCAL half-extents, the rect a projected
            //      vertex is clamped into so a screen-space grid cannot extend a
            //      finite water tile to the horizon.
            // z = the NDC x MAXIMUM, w = the FAR y edge (partner of .z above).
            glm::vec4 ProjectedGridParams2;

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(WaterUBO));
            }
        };

        // @brief One capsule disturbance as the compute shader sees it
        // (issue #967). GPU-mirror struct, so bare PascalCase fields per
        // CLAUDE.md -> Conventions.
        //
        // A capsule rather than a disc: one record covers a whole frame's hull
        // sweep, so a fast boat cannot leave a dotted trail across a dropped
        // frame. A point splat (propeller burst, impact) is P0 == P1.
        struct WaterDisturbanceSplatGpu
        {
            glm::vec4 P0Radius; // xy = p0 world XZ, z = radius (m), w = strength [0,1]
            glm::vec4 P1Shape;  // xy = p1 world XZ, z = softness (falloff exponent), w = unused
        };
        static_assert(sizeof(WaterDisturbanceSplatGpu) == 32,
                      "WaterDisturbanceSplatGpu must be two tightly packed vec4 for the std140 array stride");

        // @brief Water-disturbance field update params (binding
        // UBO_WATER_DISTURBANCE, issue #967).
        //
        // GLSL twin: the `WaterDisturbanceParams` block in
        // compute/WaterDisturbance_Update.comp. The addressing these fields
        // describe is specified once in
        // Renderer/Water/WaterDisturbanceField.h — read that before changing
        // any member here.
        //
        // The splat array is fixed-size ON PURPOSE: the bounded queue is then a
        // structural property of the format rather than a policy the CPU side
        // has to remember to enforce.
        struct WaterDisturbanceUBO
        {
            glm::ivec2 LatticeMin;     // 0  — lower corner of THIS frame's window
            glm::ivec2 PrevLatticeMin; // 8  — lower corner of the PREVIOUS frame's window
            f32 TexelSize;             // 16 — metres per texel
            f32 DecayFactor;           // 20 — this frame's multiplicative decay
            i32 Resolution;            // 24 — texels per axis
            i32 SplatCount;            // 28 — live entries in Splats
            i32 ResetAll;              // 32 — 1 = clear the whole field this dispatch
            // Foam advection (issue #1034, §2.2). The same dispatch, over the
            // same lattice, writing the .g channel of the same texture — see
            // Renderer/Water/WaterFoam.h §1 for why it rides here rather than
            // in a field of its own.
            i32 FoamEnabled;                                                       // 36 — 0 writes zero into .g, so switching advection off cannot freeze the foam
            f32 FoamDecayFactor;                                                   // 40 — the foam's OWN exponential decay; whitecaps outlive a wave, not a boat
            f32 DeltaSeconds;                                                      // 44 — the advection step. DecayFactor already folds dt in; the backtrace needs it raw
            f32 FoamDepositThreshold;                                              // 48 — fold signal at which foam starts being laid down
            f32 Pad0;                                                              // 52
            glm::vec2 FoamDrift;                                                   // 56 — mean surface current (m/s, world XZ)
            glm::vec4 FoamFFTParams;                                               // 64 — u_FFTParams for the dominant surface's cascade sum
            glm::vec4 FoamFFTCascadeParams;                                        // 80 — u_FFTCascadeParams for the same
            WaterDisturbanceSplatGpu Splats[WaterDisturbance::kMaxSplatsPerFrame]; // 96

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(WaterDisturbanceUBO));
            }
        };

        // @brief Froxel volumetric fog parameters UBO (binding 46, issue #435).
        //
        // Shared by the FroxelFogScatter/FroxelFogIntegrate compute passes and
        // the fog composite fragment shader. The fog volume has its own
        // exponential depth-slice mapping (near = camera near, far =
        // clamp(FogSettings::End, 20, 500)) independent of the cluster grid's.
        struct FroxelFogUBO
        {
            glm::mat4 InverseView;        // view -> render-relative world
            glm::mat4 InverseProjection;  // clip -> view
            glm::mat4 PrevViewProjection; // ABSOLUTE world -> previous frame clip (3D temporal reprojection)
            glm::vec4 Dims;               // xyz = volume dimensions, w = temporal blend alpha
            glm::vec4 DepthParams;        // x = near, y = far, z = log2(far/near), w = frame index
            glm::vec4 RenderOrigin;       // xyz = camera-relative render origin, w = enabled (0/1)

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(FroxelFogUBO));
            }
        };

        static_assert(sizeof(FroxelFogUBO) % 16 == 0, "FroxelFogUBO must be 16-byte aligned for std140");
        static_assert(sizeof(FroxelFogUBO) == 240, "FroxelFogUBO std140 size drifted from GLSL expectation (240 B)");

        // @brief Groom strand draw parameters (issue #1246), uploaded at
        // UBO_USER_0 (7). GLSL twin: the GroomStrandParams block in
        // GroomStrand.glsl, declared identically in both its stages.
        //
        // ONE block rather than a per-draw model block plus a params block,
        // and on the PASS-LOCAL slot rather than UBO_MODEL. A UniformBuffer
        // claims its binding point at CONSTRUCTION and nothing rebinds it, so
        // two buffers sharing binding 3 means whichever was constructed last
        // owns the slot for the whole session: the strand draw read the
        // scene's model matrices, drew nothing visible, and every later
        // consumer of binding 3 would have read the strand pass's. UBO_USER_0
        // is the slot whose contract is that its occupant rebinds and refills
        // it before its own draws, which is what this pass does.
        //
        // Mode is an int lane because it is a GroomCompositionMode the shader
        // compares against integer constants; a float lane would make an exact
        // comparison a rounding question.
        struct GroomStrandParamsUBO
        {
            glm::mat4 Model{ 1.0f };
            glm::mat4 PrevModel{ 1.0f };
            glm::vec4 Color{ 1.0f };       // rgb = neutral albedo, a unused
            glm::ivec4 IDs{ -1, 0, 0, 0 }; // x = EntityID
            glm::vec4 Viewport{ 0.0f };    // xy = pixels, z = card coverage growth blend, w = strand width cap
            glm::vec4 RampWidth{ 0.0f };   // x = ramp floor, y = width scale, z = object scale, w = alpha cutoff
            glm::ivec4 ModeFrame{ 0 };     // x = GroomCompositionMode, y = frame index, z = stochastic seed

            // ── Fibre scattering (#1247) ─────────────────────────────
            //
            // The DERIVED GroomFibreParams, not the authored fields. Deriving
            // them in the shader instead would put a pow, a sin and a
            // logarithm per fragment between the two sides of a twin whose
            // whole contract is that they agree on VALUES — and would pay for
            // it once per fragment rather than once per groom.
            //
            // Appended here rather than given a UBO of their own because the
            // engine has one buffer binding left below UBO_BINDING_LIMIT and
            // this is not what it should be spent on: the strand pass already
            // owns UBO_USER_0 and refills it per draw.
            glm::vec4 FibreSigmaEta{ 0.0f, 0.0f, 0.0f, 1.55f }; // rgb = sigma_a, w = eta
            glm::vec4 FibreLobe{ 0.0f };                        // x = V[0], y = azimuthal scale, z = intensity, w = IBL intensity
            glm::vec4 FibreSinAlpha{ 0.0f };                    // xyz = sin(2^k alpha), w unused
            glm::vec4 FibreCosAlpha{ 1.0f, 1.0f, 1.0f, 0.0f };  // xyz = cos(2^k alpha), w unused
            // x = lit at all (0 renders #1246's neutral ramp), y = h-quadrature
            // order, z = GroomFibreDebugMode, w = the cost matrix's diagnostic
            // substitutions (#1533; 1 no coat march, 2 a constant fibre; zero in
            // every shipped frame). Int lanes because all four are compared
            // against integer constants; a float lane would make an exact
            // comparison a rounding question.
            glm::ivec4 FibreModes{ 0, 4, 0, 0 };

            // ── Coat self-shadowing (#1248) ──────────────────────────
            //
            // The lanes that let a strand ask the coat-shadow volume at
            // TEX_GROOM_COAT_VOLUME how much hair is between it and each light.
            // GLSL twin: the GroomStrandParams block in GroomStrand.glsl, which
            // declares them in BOTH stages field for field — a uniform block of
            // one name must match across stages or the program fails to LINK,
            // and compiling the stages separately cannot see it.
            //
            // THEY GO UP INACTIVE AND THE SUCCESS PATH TURNS THEM ON.
            // CoatModes.x is CoatShadowMode::None here, and only the code that
            // has a built, bound volume in hand writes anything else. Every way
            // the build can fail therefore leaves the strand shader on the
            // unshadowed branch by construction rather than by someone
            // remembering to reset a flag on each early return — the structural
            // fallback technique-selection-seams.md asks for. An unshadowed coat
            // is #1247's picture, which is a legitimate state; a coat shadowed
            // by a volume that was never built is not.

            // RIGID render-relative world -> groom OBJECT space. Rigid is
            // load-bearing: the march takes ANGLES in this space to compare the
            // ray against each voxel's mean fibre direction, and a scale in here
            // would tilt every fibre by an amount that depends on which way the
            // ray points. The volume is baked in object space precisely so a
            // coat that merely moves reuses its bake.
            glm::mat4 CoatWorldToObject{ 1.0f };
            // xyz = the volume's object-space minimum corner, w = kappa, the
            // per-crossing extinction. Kappa is dimensionless and is a COAT
            // property, not a pigment one — the pigment already attenuates
            // inside each fibre and applying it twice is the double-count the
            // issue's scope note forbids.
            glm::vec4 CoatBoundsMin{ 0.0f, 0.0f, 0.0f, 1.0f };
            // xyz = 1 / (boundsMax - boundsMin), w = the march step in WORLD
            // METRES. Three voxels is the measured selection; see
            // docs/analysis/groom-coat-self-shadowing-1248.md finding 2, where a
            // coarser march is both cheaper and slightly more accurate.
            glm::vec4 CoatInvExtent{ 0.0f, 0.0f, 0.0f, 0.0f };
            // x = the EFFECTIVE GroomCoatShadow::CoatShadowMode this draw got,
            // never the requested one. An int lane because the shader compares
            // it against integer constants, and a float lane would make an exact
            // comparison a rounding question.
            //
            // y = how this groom samples the SCENE shadow (#1323), a bitfield
            //     since #1533: 1 = receives at all, 2 = the cascades bound for
            //     this draw are ShadowMap's OPAQUE copy, 4 = the atlas bound is.
            //     A map with its bit set is sampled at the strand itself; one
            //     without it at the coat's light-exit point.
            // z = the object-space box in CoatBoundsMin / CoatInvExtent is
            //     valid for the receiver OFFSET. Separate from x because the
            //     offset is gated on this groom being a CASTER while the march
            //     is gated on a volume existing, and the two are independent:
            //     a caster with no volume still has to move its receiver past
            //     its own strands, or the map occludes the coat with itself and
            //     it renders black.
            // w = a bitfield. Bits 1 and 2 (#1533) only for a GPU-deformed draw: 1 = the
            //     volume is the coat AT REST, marched from each fragment's bind
            //     point; 2 = it also holds the BODY (negative density), which the
            //     shader counts for every light no map answers for at the strand;
            //     4 = the draw is the card tier (#1625), set with any volume.
            glm::ivec4 CoatModes{ 0, 0, 0, 0 };

            // ── GPU strand deformation (#1427) ───────────────────────
            //
            // How to read the vertex stream and the SSBO_GROOM_DEFORMATION
            // buffer. They go up at mode 0 — "the stream is final", which is
            // what every unbound groom and the CPU-deformed reference path draw
            // — and only a draw whose rest stream AND frame buffer are both in
            // hand writes mode 1. GLSL twin: include/GroomStrandDeform.glsl.
            //
            // x = mode (0 final stream, 1 GPU-deformed rest stream),
            // y = 1 when guide displacements travel this frame,
            // z = root records in the buffer, w = guide slots.
            glm::ivec4 DeformModes{ 0, 0, 0, 0 };
            // Region starts in 16-byte units: x = roots, y = guide slots,
            // z = displacements; w = displacement records written this frame.
            // The guide weights start at 0, always.
            glm::ivec4 DeformBases{ 0, 0, 0, 0 };

            // ── Dual scattering (#1533) ──────────────────────────────
            //
            // What a fibre's NEIGHBOURS pass on: the GroomFibreDualScattering
            // constants, derived with the rest of the fibre parameters.
            //
            // THE .w DENSITY FACTORS GO UP ZERO AND THE SUCCESS PATH TURNS THEM
            // ON, like CoatModes.x: dual scattering counts the neighbours through
            // the coat volume, so only a draw with a built, bound volume writes
            // Zinke's d_f = d_b = 0.7, and every other draw keeps #1247/#1248's
            // shading by construction rather than by a flag being reset.
            glm::vec4 FibreForwardScatter{ 0.0f }; // rgb = a_f, w = d_f
            glm::vec4 FibreBackScatter{ 0.0f };    // rgb = A_b, w = d_b
            glm::vec4 FibreBackLobe{ 0.0f };       // x = shift, y = width (radians of theta_h), zw unused

            // ── The per-strand pigment (#1558) ───────────────────────
            //
            // GroomFibrePigmentMode::BaseColorPerStrand: the base colour every
            // strand's coat tint multiplies (.w 1), and the table the shader
            // reads the product's absorption from (GroomFibreParams::
            // PigmentTable, four entries to a lane). .w is 0 for every other
            // mode, and then neither is read.
            glm::vec4 FibrePigment{ 0.0f };
            std::array<glm::vec4, 8> FibrePigmentTable{};
            glm::vec4 SoftIntersection{ 0.0f }; // distance, protected root, water available, reserved
            // The scene's ambient ladder (#1618): DeferredLightingPass::
            // AmbientLadderControls' x (IBL rung available) and y (probe rung
            // on), so a coat's ambient comes from the rung its body's does.
            glm::vec4 Ambient{ 0.0f };
            // Wetness (#1615). WetState: x = rain, y = the soaked line in metres
            // above the coat's origin, z = the band either side of it, w = 1
            // when any of the coat is wet (0: the strand shades exactly as a
            // coat with no wetness did). WetResponse: x = absorption, y =
            // longitudinal and z = azimuthal roughness scale at full wetness.
            // WetHeight.xyz: the world-up row of the coat's transform, the
            // height an object-space point is measured on (GroomWetnessAxis).
            glm::vec4 WetState{ 0.0f, -1.0e6f, 0.05f, 0.0f };
            glm::vec4 WetResponse{ 1.0f, 1.0f, 1.0f, 0.0f };
            glm::vec4 WetHeight{ 0.0f, 1.0f, 0.0f, 0.0f };
            // The LOD cross-fade mask (#1612, MakeGroomCrossFadeLane): x = the
            // incoming tier's share t, y = the role (0 none, 1 incoming keeps
            // h < t, 2 outgoing keeps h >= t). (1, 0) draws every fragment.
            glm::vec4 CrossFade{ 1.0f, 0.0f, 0.0f, 0.0f };

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(GroomStrandParamsUBO));
            }
        };

        static_assert(sizeof(GroomStrandParamsUBO) % 16 == 0,
                      "GroomStrandParamsUBO must be 16-byte aligned for std140");
        // 704 B, cumulatively: 208 through #1246's lanes, 288 with #1247's
        // five fibre lanes, 400 with #1248's coat-shadow block (one mat4 and
        // three vec4-sized lanes), 432 with #1427's two deformation lanes, 480
        // with #1533's three dual-scattering lanes, 624 with #1558's pigment
        // lane and eight-lane table, 640 with #1614's soft-intersection lane,
        // 656 with #1618's ambient-ladder lane, 704 with #1615's three wetness
        // lanes and 720 with #1612's cross-fade lane. Every lane is vec4-sized or a mat4, so the std140 layout is the
        // C++ layout and the number is a plain sum — which is what makes this
        // assertion able to catch a lane added to one side and not the other.
        static_assert(sizeof(GroomStrandParamsUBO) == 720,
                      "GroomStrandParamsUBO std140 size drifted from GLSL expectation (720 B)");

        // @brief One groom shadow-caster draw (issue #1323), uploaded at
        // UBO_USER_0 (7). GLSL twin: the GroomShadowParams block, declared
        // identically by GroomStrandDepth.glsl (CSM cascades + the local-light
        // atlas) and VSM_GroomDepth.glsl (the Virtual Shadow Map clip levels).
        //
        // A SEPARATE, SMALL BLOCK rather than reusing GroomStrandParamsUBO, and
        // the reason is the parallel-recording contract rather than tidiness:
        // ShadowRenderPass owns one of these PER ITEM (amendment (92) rule 6 —
        // one writer per resource object per region), so its size is paid once
        // per cascade and once per atlas entry. The strand pass's 400-byte
        // block carries a fibre material and a coat-shadow volume transform,
        // none of which a depth-only raster reads.
        //
        // THE CLIP-LEVEL LANE IS THE VSM ROUTE'S ONLY EXTRA. It is an int lane
        // because the shader indexes an array with it and clamps it; a float
        // lane would make an exact index a rounding question.
        struct GroomShadowParamsUBO
        {
            /// Render-relative model matrix (issue #429), matching the space
            /// the shadow camera UBO's light VP was shifted into.
            glm::mat4 Model{ 1.0f };
            /// x = width scale (the per-groom authoring scale; the per-role
            /// coverage compensation is in the stream's radii since #1428, so
            /// the caster is as thick as the drawn coat),
            /// y = the transform's mean axis length,
            /// z = the target's resolution in texels,
            /// w = the width floor in texels. See Groom/GroomShadowWidening.h.
            glm::vec4 Width{ 1.0f, 1.0f, 1024.0f, 1.0f };
            /// x = VSM clip level, or local-light layer when z == 1 (#1592);
            /// x and z are unread by the cascade/atlas route. y = the frame
            /// index the cross-fade hash is taken at (#1612). z = the VSM
            /// domain: 0 a clip level, 1 a local-light layer.
            glm::ivec4 Modes{ 0, 0, 0, 0 };
            /// GPU strand deformation (#1427), mirrored lane for lane from
            /// GroomStrandParamsUBO so include/GroomStrandDeform.glsl reads the
            /// same numbers in the depth shaders as in the strand shader. Mode 0
            /// is a final stream and neither lane is read.
            glm::ivec4 DeformModes{ 0, 0, 0, 0 };
            glm::ivec4 DeformBases{ 0, 0, 0, 0 };
            /// The LOD cross-fade mask (#1612), GroomStrandParamsUBO::CrossFade's
            /// lanes: a fading coat's two tiers cast through the same
            /// complementary masks they are drawn with, so the shadow and the
            /// colour agree mid-fade.
            glm::vec4 CrossFade{ 1.0f, 0.0f, 0.0f, 0.0f };

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(GroomShadowParamsUBO));
            }
        };

        static_assert(sizeof(GroomShadowParamsUBO) % 16 == 0,
                      "GroomShadowParamsUBO must be 16-byte aligned for std140");
        // 144 B: one mat4 (64) plus five vec4-sized lanes (80; the fifth is
        // #1612's cross-fade lane). Every lane is
        // vec4-sized or a mat4, so the std140 layout is the C++ layout and the
        // number is a plain sum — which is what lets this catch a lane added to
        // one side and not the other.
        static_assert(sizeof(GroomShadowParamsUBO) == 144,
                      "GroomShadowParamsUBO std140 size drifted from GLSL expectation (144 B)");

        // @brief The GPU root evaluation's dispatch (#1533 E1), uploaded at
        // UBO_USER_0 (7) right before it. GLSL twin: the GroomRootFrameParams
        // block in compute/GroomRootFrames.comp.
        //
        // AT 7, the number every groom draw rebinds (GroomStrandParams,
        // GroomShadowParams), so the dispatch can neither clobber a draw's block
        // nor inherit one: the pass records it outside any draw, and the next
        // groom draw binds its own. The within-shader rule holds -- the compute
        // declares nothing else at 7.
        struct GroomRootFrameParamsUBO
        {
            /// The bound surface's space into the groom's, this frame and the
            /// frame the previous palette belongs to (GroomDeformationInputs).
            glm::mat4 SurfaceToGroom{ 1.0f };
            glm::mat4 PrevSurfaceToGroom{ 1.0f };
            /// x = drawn roots, y = bones, z = 1 when last frame's pose is
            /// usable (else the previous frame is this one), w = vertices.
            glm::ivec4 Counts{ 0, 0, 0, 0 };
            /// The deformation buffer's regions, in 16-byte units: x = root
            /// records (written), y = skin records, z = vertices, w = palette.
            glm::ivec4 Bases{ 0, 0, 0, 0 };
            /// x = the bind frames a root the binding does not reach is held
            /// on; yzw unused.
            glm::ivec4 Bind{ 0, 0, 0, 0 };

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(GroomRootFrameParamsUBO));
            }
        };

        static_assert(sizeof(GroomRootFrameParamsUBO) % 16 == 0,
                      "GroomRootFrameParamsUBO must be 16-byte aligned for std140");
        // Two mat4 (128) and three ivec4 lanes (48): every member is a mat4 or
        // vec4-sized, so the std140 layout is the C++ layout.
        static_assert(sizeof(GroomRootFrameParamsUBO) == 176,
                      "GroomRootFrameParamsUBO std140 size drifted from GLSL expectation (176 B)");

        // @brief The GPU guide expansion's dispatch (#1589), uploaded at
        // UBO_USER_0 (7) right before it, as GroomRootFrameParamsUBO is and for
        // the same reason. GLSL twin: the GroomExpandGuideParams block in
        // compute/GroomExpandGuides.comp; filled from
        // GroomDeformBuffer::GuideExpansionDispatch.
        struct GroomExpandGuideParamsUBO
        {
            /// x = guide slots, y = simulated guides, z = 1 when there is a
            /// previous frame (else it is this one), w = simulated points.
            glm::ivec4 Counts{ 0, 0, 0, 0 };
            /// The deformation buffer's regions it reads, in 16-byte units:
            /// x = stand-ins, y = slot windows, z = guide offsets, w = source.
            glm::ivec4 Bases{ 0, 0, 0, 0 };
            /// x = the displacement records it writes; yzw unused.
            glm::ivec4 Target{ 0, 0, 0, 0 };

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(GroomExpandGuideParamsUBO));
            }
        };

        // Three ivec4 lanes: the std140 layout is the C++ layout.
        static_assert(sizeof(GroomExpandGuideParamsUBO) == 48,
                      "GroomExpandGuideParamsUBO std140 size drifted from GLSL expectation (48 B)");

        // @brief Auto-exposure metering/adaptation parameters (issue #691),
        // uploaded at UBO_AUTO_EXPOSURE (58). GLSL twin: the
        // AutoExposureParams block shared verbatim by
        // compute/AutoExposureHistogram.comp and compute/AutoExposureAverage.comp
        // — these values were bare uniforms fed by ComputeShader::Set*, which
        // the Vulkan SPIR-V route cannot express (Set* is a deliberate no-op
        // there). Every member is written once per frame before the histogram
        // dispatch; members a given shader ignores are simply unread.
        struct AutoExposureUBO
        {
            glm::vec2 MeterSize; // metering grid dimensions (capped)
            f32 MinLogLum;       // histogram lower bound (log2 luminance)
            f32 InvLogLumRange;  // 1 / (maxLogLum - minLogLum)
            f32 LogLumRange;     // maxLogLum - minLogLum
            f32 Dt;              // frame delta time (seconds)
            f32 SpeedUp;         // adaptation rate when brightening
            f32 SpeedDown;       // adaptation rate when darkening
            f32 ExposureCompensation;
            f32 MinExposure;
            f32 MaxExposure;
            f32 LowPercentile;  // metered-population band, low bound
            f32 HighPercentile; // metered-population band, high bound
            f32 Pad0;
            glm::vec2 Pad1;

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(AutoExposureUBO));
            }
        };

        static_assert(sizeof(AutoExposureUBO) % 16 == 0, "AutoExposureUBO must be 16-byte aligned for std140");
        static_assert(sizeof(AutoExposureUBO) == 64, "AutoExposureUBO std140 size drifted from GLSL expectation (64 B)");

        // @brief HZB downsample-batch parameters (issue #691),
        // uploaded at UBO_HZB (59). GLSL twin: the HZBParams block in
        // compute/HZB.comp. Refilled before EVERY 4-mip dispatch batch (the
        // values change per batch) — legal on both routes: GL re-uploads the
        // bound buffer, the Vulkan backend's arena-versioned UBOs mint a new
        // per-dispatch address on each SetData (ADR 0011 §4).
        struct HZBParamsUBO
        {
            glm::vec2 DispatchThreadIdToBufferUV; // reserved: HZB.comp addresses texels by integer (#1503)
            glm::vec2 InputViewportMaxBound;      // the source's rendered extent in texels, (0, 0) = the whole source (#1537)
            glm::vec2 InvSize;                    // reserved: likewise
            i32 FirstLod;                         // starting destination mip level
            i32 IsFirstPass;                      // 1 = read scene depth, 0 = read HZB
            i32 ReduceOp;                         // 0 = max (farthest), 1 = min (nearest)
            i32 Pad0;
            glm::vec2 Pad1;

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(HZBParamsUBO));
            }
        };

        static_assert(sizeof(HZBParamsUBO) % 16 == 0, "HZBParamsUBO must be 16-byte aligned for std140");
        static_assert(sizeof(HZBParamsUBO) == 48, "HZBParamsUBO std140 size drifted from GLSL expectation (48 B)");

        // @brief GTAO denoise direction (issue #691), uploaded at
        // UBO_GTAO_DENOISE (60). GLSL twin: the GTAODenoiseParams block in
        // compute/GTAO_Denoise.comp. Refilled per ping-pong pass.
        struct GTAODenoiseUBO
        {
            i32 BlurHorizontal; // 1 = horizontal, 0 = vertical
            i32 Pad0;
            glm::vec2 Pad1;

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(GTAODenoiseUBO));
            }
        };

        static_assert(sizeof(GTAODenoiseUBO) % 16 == 0, "GTAODenoiseUBO must be 16-byte aligned for std140");
        static_assert(sizeof(GTAODenoiseUBO) == 16, "GTAODenoiseUBO std140 size drifted from GLSL expectation (16 B)");

        // =====================================================================
        // Compute bare-uniform migration (issue #691)
        //
        // The eight blocks below all exist for ONE reason: GLSL-for-Vulkan
        // forbids a non-opaque uniform outside a block, so every `uniform float
        // u_Foo;` in a .comp was a hard SPIR-V compile error — and
        // VulkanComputeShader::Set* is a deliberate no-op, so even a shader that
        // did compile would read zeros. Migrating the values into std140 blocks
        // is legal on BOTH routes (GL compute at 460 core takes UBO blocks), so
        // per docs/agent-rules/glsl-shaders.md §5f the GLSL declarations do NOT
        // fork per backend.
        //
        // Where two or three shaders of one system share a parameter set, they
        // share ONE block declared VERBATIM in each file (the AutoExposure
        // precedent above) — never two different lengths at one binding, which
        // is exactly why GTAODenoise got a binding of its own.
        //
        // Members a given shader does not read are simply unread; every filler
        // is a fresh value-initialised struct, so a code path that used to skip
        // a Set* call (leaving GL's per-program uniform state at its previous
        // value) now gets a deterministic zero instead of a stale one.
        // =====================================================================

        // @brief GPU particle simulation parameters, uploaded at
        // UBO_PARTICLE_SIM (61). GLSL twin: the ParticleSimParams block shared
        // verbatim by compute/Particle_Simulate.comp (15 of the members),
        // compute/Particle_Emit.comp (EmitCount + MaxParticles) and
        // compute/Particle_Compact.comp (MaxParticles). One refill per dispatch
        // — Emit/Simulate/Compact run back to back inside one frame.
        struct GPUParticleParamsUBO
        {
            glm::vec3 Gravity;         // 0  — world-space gravity vector
            f32 DeltaTime;             // 12
            f32 DragCoefficient;       // 16
            u32 MaxParticles;          // 20
            i32 EmitCount;             // 24 — Particle_Emit only
            i32 EnableGravity;         // 28
            i32 EnableDrag;            // 32
            i32 EnableWind;            // 36
            f32 WindInfluence;         // 40
            i32 EnableNoise;           // 44
            f32 NoiseStrength;         // 48
            f32 NoiseFrequency;        // 52
            i32 EnableGroundCollision; // 56
            f32 GroundY;               // 60
            f32 CollisionBounce;       // 64
            f32 CollisionFriction;     // 68
            glm::vec2 Pad0;            // 72
            glm::vec3 WrapMin;         // 80 — corner of the volume particles wrap round in
            i32 EnableWrap;            // 92
            glm::vec3 WrapSize;        // 96
            f32 WindDriftLimit;        // 108 — m/s the wind carries a particle at most; 0: no limit
            glm::vec4 FallLowerEdge;   // 112 — PrecipitationView's edges; zero: falls as it likes
            glm::vec4 FallUpperEdge;   // 128
            glm::vec4 CarryFrom;       // 144 — PrecipitationCarry; all zero: stays in the world
            glm::vec4 CarryTo;         // 160
            glm::vec4 CarryTurn;       // 176 — a quaternion, xyzw

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(GPUParticleParamsUBO));
            }
        };

        static_assert(sizeof(GPUParticleParamsUBO) % 16 == 0,
                      "GPUParticleParamsUBO must be 16-byte aligned for std140");
        static_assert(sizeof(GPUParticleParamsUBO) == 192,
                      "GPUParticleParamsUBO std140 size drifted from GLSL expectation (192 B)");

        // @brief Wind volume generation parameters, uploaded at
        // UBO_WIND_GENERATE (62). GLSL twin: the WindGenerateParams block in
        // compute/Wind_Generate.comp. NOT the same thing as UBO_WIND (15), the
        // WindData block every *consumer* samples — this one is the producer's
        // own grid/turbulence description and is written once per generation.
        struct WindGenerateUBO
        {
            glm::vec3 GridMin;       // 0  — world-space AABB minimum corner
            f32 GridWorldSize;       // 12 — side length of the cube (m)
            f32 WindSpeed;           // 16 — sustained speed (m/s)
            i32 GridResolution;      // 20 — voxels per axis
            f32 TurbulenceIntensity; // 24
            f32 TurbulenceScale;     // 28
            f32 Time;                // 32 — the wind's clock (s)
            f32 Pad0;                // 36
            f32 Pad1;                // 40
            f32 Pad2;                // 44

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(WindGenerateUBO));
            }
        };

        static_assert(sizeof(WindGenerateUBO) % 16 == 0, "WindGenerateUBO must be 16-byte aligned for std140");
        static_assert(sizeof(WindGenerateUBO) == 48,
                      "WindGenerateUBO std140 size drifted from GLSL expectation (48 B)");

        // @brief Snow clipmap compute parameters, uploaded at UBO_SNOW_COMPUTE
        // (66). GLSL twin: the SnowComputeParams block shared verbatim by
        // compute/Snow_Accumulate.comp and compute/Snow_Deform.comp — the two
        // agree on the clipmap trio (Center/Extent/Resolution) and each reads
        // its own tail. Refilled before each of the two dispatches.
        struct SnowComputeUBO
        {
            glm::vec2 ClipmapCenter; // 0  — world XZ centre
            f32 ClipmapExtent;       // 8  — world-space side length
            i32 Resolution;          // 12 — texels per axis
            f32 DeltaTime;           // 16 — Snow_Accumulate only, from here down
            f32 AccumulationRate;    // 20 — m of snow per second
            f32 MaxDepth;            // 24
            f32 MeltRate;            // 28
            f32 RestorationRate;     // 32 — deformation fill-back speed (m/s)
            f32 SnowDensity;         // 36 — 0 = powder, 1 = packed
            i32 StampCount;          // 40 — Snow_Deform only
            f32 UndisturbedDepth;    // 44 — previous uniform depth without local stamps

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(SnowComputeUBO));
            }
        };

        static_assert(sizeof(SnowComputeUBO) % 16 == 0, "SnowComputeUBO must be 16-byte aligned for std140");
        static_assert(sizeof(SnowComputeUBO) == 48, "SnowComputeUBO std140 size drifted from GLSL expectation (48 B)");

        // @brief Hydraulic-erosion droplet parameters, uploaded at
        // UBO_TERRAIN_EROSION (67). GLSL twin: the TerrainErosionParams block in
        // compute/Terrain_Erosion.comp. Refilled per erosion iteration (Seed
        // advances each call).
        struct TerrainErosionUBO
        {
            u32 Resolution;          // 0  — square heightmap resolution
            u32 MaxDropletSteps;     // 4
            u32 Seed;                // 8  — RNG seed offset
            u32 DropletCount;        // 12
            f32 Inertia;             // 16
            f32 SedimentCapacity;    // 20
            f32 MinSedimentCapacity; // 24
            f32 DepositSpeed;        // 28
            f32 ErodeSpeed;          // 32
            f32 EvaporateSpeed;      // 36
            f32 Gravity;             // 40
            f32 InitialWater;        // 44
            f32 InitialSpeed;        // 48
            i32 ErosionRadius;       // 52 — brush radius in texels
            glm::vec2 Pad0;          // 56

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(TerrainErosionUBO));
            }
        };

        static_assert(sizeof(TerrainErosionUBO) % 16 == 0, "TerrainErosionUBO must be 16-byte aligned for std140");
        static_assert(sizeof(TerrainErosionUBO) == 64,
                      "TerrainErosionUBO std140 size drifted from GLSL expectation (64 B)");

        // @brief GPU terrain brush parameters, uploaded at UBO_TERRAIN_BRUSH
        // (83). GLSL twin: the TerrainBrushParams block in
        // include/TerrainBrushParams.glsl, included by both
        // compute/Terrain_SculptBrush.comp and compute/Terrain_PaintBrush.comp.
        //
        // ONE block for both kernels — see the UBO_TERRAIN_BRUSH comment for why
        // there was no second slot to give the paint kernel. The fields the two
        // do not share are simply left at their defaults by the kernel that does
        // not read them: SrcRect / TargetHeight / InvHeightScale / Tool are
        // sculpt-only, TargetLayer / LayerCount are paint-only.
        //
        // Radius is in WORLD units and CenterNorm in normalized terrain coords,
        // matching TerrainBrush::Apply exactly. Passing a texel-space radius here
        // would be the space mismatch docs/agent-rules/cpu-gpu-surface-parity.md
        // is written about: it looks right on a square terrain and silently makes
        // the brush an ellipse on every other one.
        struct TerrainBrushUBO
        {
            glm::ivec4 Rect;      //  0 — destination rect (x, y, w, h) in texels
            glm::ivec4 SrcRect;   // 16 — sculpt scratch region (x, y, w, h) in texels
            glm::vec2 CenterNorm; // 32 — brush centre, normalized terrain coords
            glm::vec2 WorldSize;  // 40 — terrain world size (X, Z)
            f32 Radius;           // 48 — brush radius, WORLD units
            f32 StrengthDt;       // 52 — Strength * deltaTime
            f32 Falloff;          // 56
            f32 TargetHeight;     // 60 — Flatten/Level target, normalized height
            f32 InvHeightScale;   // 64
            i32 Tool;             // 68 — TerrainBrushTool
            i32 Resolution;       // 72 — square resolution of the edited target
            i32 TargetLayer;      // 76 — paint: layer index [0, 8)
            i32 LayerCount;       // 80 — paint: layers spanned by re-normalisation
            // Three scalars rather than an ivec3 — see the GLSL twin: std140 would
            // align an ivec3 to 16 and move the projection vectors by one lane.
            i32 Pad0;                   // 84
            i32 Pad1;                   // 88
            i32 Pad2;                   // 92
            glm::vec4 GridAxes;         // projected terrain X and Z basis vectors
            glm::vec4 HeightProjection; // normalized height scale.xy and hit offset.zw in world XZ

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(TerrainBrushUBO));
            }
        };

        static_assert(sizeof(TerrainBrushUBO) % 16 == 0, "TerrainBrushUBO must be 16-byte aligned for std140");
        static_assert(sizeof(TerrainBrushUBO) == 128,
                      "TerrainBrushUBO std140 size drifted from GLSL expectation (128 B)");

        // @brief Forward+ / clustered light-culling dispatch parameters,
        // uploaded at UBO_LIGHT_CULLING (68). GLSL twin: the LightCullingParams
        // block in compute/LightCulling.comp. Distinct from ForwardPlusUBO (7),
        // which carries the *shading*-side slice scale/bias — this one is the
        // culler's own view/projection + per-frame light counts.
        struct LightCullingUBO
        {
            glm::mat4 ViewMatrix;              // 0
            glm::mat4 InverseProjectionMatrix; // 64
            u32 PointLightCount;               // 128
            u32 SpotLightCount;                // 132
            u32 SphereAreaLightCount;          // 136
            u32 MaxLightsPerCluster;           // 140
            f32 NearPlane;                     // 144 — positive distance
            f32 FarPlane;                      // 148 — positive distance
            glm::uvec2 ScreenSize;             // 152 — depth texture extent
            glm::uvec4 ClusterParams;          // 160 — xyz counts, w active-list word offset
            glm::uvec4 LayoutParams;           // 176 — x depth-metadata word offset, yzw reserved

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(LightCullingUBO));
            }
        };

        static_assert(sizeof(LightCullingUBO) % 16 == 0, "LightCullingUBO must be 16-byte aligned for std140");
        static_assert(sizeof(LightCullingUBO) == 192,
                      "LightCullingUBO std140 size drifted from GLSL expectation (192 B)");

        // @brief Virtualized-geometry cluster-cull parameters, uploaded at
        // UBO_VIRTUAL_CLUSTER_CULL (69). GLSL twin: the VirtualClusterCullParams
        // block in compute/VirtualClusterCull.comp. Refilled PER DISPATCH: the
        // main view loops one dispatch per instance with InstanceIndex changing,
        // and the shadow path re-fills the whole block in ortho mode. Per-
        // dispatch SetData is the documented pattern (GL re-uploads the
        // bound buffer; the Vulkan arena mints a fresh address each SetData).
        struct VirtualClusterCullUBO
        {
            glm::mat4 OcclusionViewProjection; // 0  — the VP the bound pyramid was rendered with
            glm::vec2 HZBSize;                 // 64 — HZB texels (power-of-2)
            glm::vec2 HZBUVFactor;             // 72 — viewport / HZB size
            u32 InstanceIndex;                 // 80
            f32 ViewportHeight;                // 84 — pixels
            f32 SwRasterThresholdPixels;       // 88 — 0 disables the SW path
            i32 OrthoMode;                     // 92 — 1 = shadow cascade
            f32 OrthoErrorScale;               // 96
            i32 OcclusionEnabled;              // 100
            i32 HZBMipCount;                   // 104
            f32 OcclusionDepthBias;            // 108
            i32 WriteRejected;                 // 112 — phase 1 defers instead of dropping
            i32 Phase2;                        // 116
            u32 RejectCapacity;                // 120
            u32 CommandSlotBase;               // 124
            u32 ArgsSlotBase;                  // 128
            i32 DebugDrawClusters;             // 132 — bit field, 0 = off (issue #725)
            u32 DebugDrawClusterStride;        // 136
            u32 SwCapacity;                    // 140 — SW-raster work-list record capacity (this frame's cluster count)
            // ---- Culling-camera override (issue #726) ---------------------
            // Unlike InstanceCullUBO's unconditional field, this one is a
            // flagged override because THIS shader is bound by two views: the
            // main perspective view and the ortho shadow cascades, which pass
            // their light matrices through the camera UBO. The shadow path
            // leaves the value-initialised struct alone, so CullOverride == 0
            // and it reads the camera UBO exactly as before — the same
            // "zero-init reproduces the old behaviour" contract the rest of this
            // block relies on. The main view always sets it (frozen or not), so
            // the override path is exercised every frame rather than only while
            // the observer is on.
            glm::mat4 CullViewProjection; // 144 — render-origin-relative
            glm::vec4 CullCameraPosition; // 208 — xyz relative pos, w = override enable
            // x = |projection[1][1]| (cot(fovY/2)), y = near-plane distance —
            // the two scalars ProjectErrorPixels()/NearPlane() would otherwise
            // pull out of the camera UBO's projection. Extracted CPU-side
            // because the frozen projection is not on the GPU anywhere else.
            glm::vec4 CullProjParams; // 224
            // ---- Virtual Shadow Map page gate (issue #1149) ----------------
            // Set only by the VSM route, which culls the same clusters once per
            // CLIP LEVEL. A cluster whose page footprint covers no DIRTY page in
            // that level has nothing to contribute — the level already holds
            // valid texels for it — so it is rejected before it reaches the
            // command stream. That is what makes the VG shadow cost follow the
            // page requests rather than the number of shadow views.
            //
            // x = clip level, or -1 when the gate is OFF; y, z = that level's
            // wrapped PageOffset; w unused. The shader treats x < 0 as "no gate".
            //
            // THE DEFAULT IS -1, NOT 0, and that is the whole of the safety here.
            // Every other filler of this block — the main camera's virtual-
            // geometry pass, the CSM cascades, the atlas faces, the parity test —
            // value-initialises it and sets only the fields it needs, which is
            // this block's documented contract. A default of 0 would name CLIP
            // LEVEL 0 with the gate ON, and every one of those views would reject
            // its geometry against a page pyramid that has nothing to do with it:
            // no virtual geometry anywhere, no error, nothing to grep for. Pinned
            // by VirtualGeometryVirtualShadow
            // .TheDirtyPageGateIsOffInAZeroInitialisedCullBlock.
            glm::ivec4 VsmPageGate{ -1, 0, 0, 0 }; // 240

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(VirtualClusterCullUBO));
            }
        };

        static_assert(sizeof(VirtualClusterCullUBO) % 16 == 0,
                      "VirtualClusterCullUBO must be 16-byte aligned for std140");
        static_assert(sizeof(VirtualClusterCullUBO) == 256,
                      "VirtualClusterCullUBO std140 size drifted from GLSL expectation (256 B)");

        // @brief Virtualized-geometry software-raster / debug-colorize
        // parameters, uploaded at UBO_VIRTUAL_RASTER (70). GLSL twin: the
        // VirtualRasterParams block shared verbatim by
        // compute/VirtualClusterRaster.comp (both the portable and the INT64
        // variant of the same file) and compute/VirtualDebugColorize.comp —
        // whose former u_Width/u_Height were RENAMED to the raster's
        // u_ViewportWidth/u_ViewportHeight so one block serves both. Refilled
        // per dispatch: the portable raster runs two passes that differ only in
        // Phase.
        struct VirtualRasterUBO
        {
            u32 ViewportWidth;  // 0 — visibility-buffer / debug-target width
            u32 ViewportHeight; // 4
            u32 Phase;          // 8 — portable raster: 0 = depth atomicMin, 1 = payload write
            f32 OverdrawScale;  // 12 — colorize: count mapping to the hot end of the ramp
            // 16 — records the software-raster work list can hold (issue #1058).
            // The raster bounds its work-list index by THIS and not by the list's
            // own Count: the cull's `atomicAdd(swList.Count, 1)` is unguarded
            // (issue #862 bounded the append, not the counter), so bounding the
            // read by Count would let a GPU overflow inflate the very number the
            // read is bounded by, and Records[] is reached by a bare device
            // address with no bounds. 0 = an empty list.
            u32 SwListCapacity;
            // 20/24 — ndc.z -> window depth, as (scale, bias), from
            // RHI::NdcToWindowDepthScaleBias(). The software rasterizer does its
            // own perspective divide, so it must apply the mapping fixed function
            // would have applied, and that differs per backend (GL 0.5/0.5;
            // Vulkan 1/0, because AdjustProjectionForBackend already mapped clip
            // z to [0, w]). Passed as data so the GLSL stays source-identical.
            f32 DepthScale;
            f32 DepthBias;
            // 28 — +1 on GL, -1 on Vulkan, from RHI::WindowSpaceFrontFaceSign().
            // The software raster computes its own window-space area determinant,
            // and on Vulkan that space is the framebuffer's (y down) rather than
            // GL's window space (y up) — one mirror, which negates the sign. A
            // triangle is front-facing when signedArea * FrontFaceSign > 0.
            f32 FrontFaceSign;

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(VirtualRasterUBO));
            }
        };

        static_assert(sizeof(VirtualRasterUBO) % 16 == 0, "VirtualRasterUBO must be 16-byte aligned for std140");
        static_assert(sizeof(VirtualRasterUBO) == 32,
                      "VirtualRasterUBO std140 size drifted from GLSL expectation (32 B)");

        // @brief GPU instance-cull parameters, uploaded at UBO_INSTANCE_CULL
        // (71). GLSL twin: the InstanceCullParams block shared verbatim by
        // compute/InstanceOcclusionCull.comp and compute/InstanceFrustumCull.comp
        // — the frustum-only variant reads the first three members and ignores
        // the occlusion tail, which the always-fresh struct leaves at zero
        // (u_OcclusionEnabled == 0 is exactly the frustum-only behaviour the
        // old "just don't call Set*" path relied on).
        struct InstanceCullUBO
        {
            glm::mat4 PrevViewProjection;  // 0  — the VP matching the bound HZB
            glm::vec4 LocalBoundingSphere; // 64 — xyz = centre, w = radius (pre-expansion)
            glm::vec2 HZBSize;             // 80
            glm::vec2 HZBUVFactor;         // 88
            u32 InstanceCount;             // 96
            f32 RadiusExpansion;           // 100
            i32 OcclusionEnabled;          // 104 — 0 = frustum only
            i32 HZBMipCount;               // 108
            f32 OcclusionDepthBias;        // 112
            i32 WriteRejected;             // 116 — phase 1 appends to the reject list
            i32 Phase2;                    // 120
            // 124 — entries the cull's compacted output (and, in phase 1, the
            // reject list) may hold. Was a pad slot, which is why this and #726's
            // CullViewProjection below are complementary rather than competing:
            // #726 added a mat4 at 128 and left the pad alone, #721 spent the
            // pad. The shader BOUND-CHECKS its atomic append against this and
            // reports the refusal through the GPU readback-stats channel
            // (issue #721) instead of writing past the allocation. Set to the
            // real allocation size in production; the
            // `GPUFrustumCuller::SetDebugOutputCapacity` knob shrinks it on
            // demand, which is how acceptance criterion #2 forces a genuine
            // truncation rather than faking a flag.
            u32 OutputCapacity; // 124
            // The CULLING camera's view-projection, made relative to this
            // frame's render origin (issue #726). Read UNCONDITIONALLY by both
            // instance-cull shaders in place of the camera UBO's
            // u_ViewProjection: the camera UBO describes the observer once the
            // culling camera is frozen, and a cull that follows the observer is
            // precisely the "plausible but not the frozen set" lie the observer
            // camera exists to rule out. Equal to the camera UBO's relative VP
            // whenever nothing is frozen, so the frozen path is not a
            // separately-rotting branch — it is the only path.
            glm::mat4 CullViewProjection; // 128

            // ADR 0011 §4.2: byte offset of SSBO_INSTANCE_DATA's address in
            // the compatible graphics shader's reflected root struct.
            // UINT32_MAX disables publication for GL, occlusion, or an
            // incompatible shader. The tail padding preserves std140.
            u32 RootDataOffsetBytes = UINT32_MAX; // 192
            u32 Pad0 = 0;                         // 196
            u32 Pad1 = 0;                         // 200
            u32 Pad2 = 0;                         // 204

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(InstanceCullUBO));
            }
        };

        static_assert(sizeof(InstanceCullUBO) % 16 == 0, "InstanceCullUBO must be 16-byte aligned for std140");
        static_assert(sizeof(InstanceCullUBO) == 208,
                      "InstanceCullUBO std140 size drifted from GLSL expectation (208 B)");

        // @brief Ocean FFT compute-chain parameters, uploaded at UBO_OCEAN_FFT
        // (73). GLSL twin: the OceanFFTParams block shared verbatim by
        // compute/Ocean_SpectrumEvolve.comp, compute/Ocean_FFTButterfly.comp
        // and compute/Ocean_Assemble.comp (the SnowComputeUBO precedent): the
        // three agree on Resolution and each reads its own slice of the tail.
        // Refilled PER DISPATCH — Stage/Vertical change on every butterfly
        // iteration (2·log2(N) dispatches per Evaluate).
        struct OceanFFTUBO
        {
            i32 Resolution; // 0  — N (power of two), read by all three passes
            f32 PatchSize;  // 4  — L, world tile size (m) — SpectrumEvolve only
            f32 Gravity;    // 8  — g — SpectrumEvolve only
            f32 Time;       // 12 — t (seconds) — SpectrumEvolve only
            i32 Stage;      // 16 — 0 .. log2(N)-1 — FFTButterfly only
            i32 Vertical;   // 20 — 0 = rows, 1 = columns — FFTButterfly only
            f32 Choppiness; // 24 — λ, horizontal-displacement scale — Assemble only
            // 28 — which layer of the cascade texture arrays the Assemble pass
            // writes (issue #969). The multi-cascade field runs one full
            // evolve/butterfly/assemble chain per band and stores each band in
            // its own array layer; a single-cascade field is layer 0 of a
            // one-layer array, so this is 0 on the fallback path. Used by
            // Assemble only, like Choppiness above.
            i32 CascadeLayer; // 28

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(OceanFFTUBO));
            }
        };

        static_assert(sizeof(OceanFFTUBO) % 16 == 0, "OceanFFTUBO must be 16-byte aligned for std140");
        static_assert(sizeof(OceanFFTUBO) == 32, "OceanFFTUBO std140 size drifted from GLSL expectation (32 B)");

        // @brief Cloud-noise volume bake parameters, uploaded at
        // UBO_CLOUD_NOISE_GEN (74). GLSL twin: the CloudNoiseGenParams block in
        // compute/CloudNoise_Generate.comp. Refilled per dispatch — the bake
        // runs twice (base 128³, detail 32³) at startup, not per frame.
        struct CloudNoiseGenUBO
        {
            i32 Mode;    // 0  — 0 = base, 1 = detail
            i32 Size;    // 4  — texels per axis (128 base, 32 detail)
            f32 InvSize; // 8  — 1.0 / Size (computed on the CPU)
            f32 Pad0;    // 12

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(CloudNoiseGenUBO));
            }
        };

        static_assert(sizeof(CloudNoiseGenUBO) % 16 == 0, "CloudNoiseGenUBO must be 16-byte aligned for std140");
        static_assert(sizeof(CloudNoiseGenUBO) == 16,
                      "CloudNoiseGenUBO std140 size drifted from GLSL expectation (16 B)");

        // @brief Cloud shadow-map generation parameters, uploaded at
        // UBO_CLOUD_SHADOW_GEN (75). GLSL twin: the CloudShadowGenParams block
        // in compute/CloudShadow_Generate.comp — the GENERATOR's own map
        // placement; NOT folded into CloudscapeUBO (53), whose block is shared
        // by every cloud-field consumer. Refilled once per frame.
        struct CloudShadowGenUBO
        {
            glm::vec2 ShadowCenter; // 0  — world XZ of the map center (texel-snapped)
            f32 ShadowWorldSize;    // 8  — world meters covered by the full map
            i32 ShadowResolution;   // 12 — texels per axis

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(CloudShadowGenUBO));
            }
        };

        static_assert(sizeof(CloudShadowGenUBO) % 16 == 0, "CloudShadowGenUBO must be 16-byte aligned for std140");
        static_assert(sizeof(CloudShadowGenUBO) == 16,
                      "CloudShadowGenUBO std140 size drifted from GLSL expectation (16 B)");

        // @brief Precipitation→snow accumulation feed parameters, uploaded at
        // UBO_PRECIPITATION_FEED (76). GLSL twin: the PrecipitationFeedParams
        // block in compute/Precipitation_Feed.comp. Clipmap trio first (the
        // SnowComputeUBO ordering) so the vec2 sits on its natural 8-byte
        // boundary with no implicit padding. Refilled once per update.
        struct PrecipitationFeedUBO
        {
            glm::vec2 ClipmapCenter;  // 0  — world XZ centre of the snow clipmap
            f32 ClipmapExtent;        // 8  — half-extent in world units
            i32 ClipmapResolution;    // 12 — texels per axis (e.g. 2048)
            f32 AccumulationFeedRate; // 16 — depth each landed particle contributes
            f32 GroundY;              // 20 — ground plane Y
            f32 GroundThreshold;      // 24 — ground-contact tolerance
            f32 Pad0;                 // 28

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(PrecipitationFeedUBO));
            }
        };

        static_assert(sizeof(PrecipitationFeedUBO) % 16 == 0,
                      "PrecipitationFeedUBO must be 16-byte aligned for std140");
        static_assert(sizeof(PrecipitationFeedUBO) == 32,
                      "PrecipitationFeedUBO std140 size drifted from GLSL expectation (32 B)");

        // @brief Reflection-probe cluster-cull params (issue #691),
        // uploaded at UBO_REFLECTION_PROBE_CULL (77). GLSL twin: the
        // ReflectionProbeCullParams block in compute/ReflectionProbeCull.comp.
        // The SEVENTH bare-uniform compute file — invisible to the
        // sweep because its pass never ran in that session's live log; found
        // by the first --rhi=vulkan editor launch afterwards.
        struct ReflectionProbeCullUBO
        {
            glm::mat4 ViewMatrix;              // 0   — RELATIVE world -> view
            glm::mat4 InverseProjectionMatrix; // 64
            f32 NearPlane;                     // 128
            f32 FarPlane;                      // 132
            glm::vec2 Pad0;                    // 136

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(ReflectionProbeCullUBO));
            }
        };

        static_assert(sizeof(ReflectionProbeCullUBO) % 16 == 0,
                      "ReflectionProbeCullUBO must be 16-byte aligned for std140");
        static_assert(sizeof(ReflectionProbeCullUBO) == 144,
                      "ReflectionProbeCullUBO std140 size drifted from GLSL expectation (144 B)");

        // @brief GPU prefix-sum (parallel scan) dispatch params (issue #713),
        // uploaded at UBO_PREFIX_SUM (79). GLSL twin: the PrefixSumParams block
        // declared VERBATIM in compute/PrefixSum_Scan.comp and
        // compute/PrefixSum_AddBlockOffsets.comp — one block, one layout, each
        // shader reading only the members it needs (the same convention the
        // instance-cull and particle blocks use).
        //
        // Refilled PER DISPATCH: `GPUPrefixSum::ExclusiveScanInPlace` recurses
        // over levels of block totals, and every level has its own Count.
        struct PrefixSumUBO
        {
            u32 Count = 0;          // 0  — elements in THIS level's buffer
            u32 WriteBlockSums = 0; // 4  — scan pass: emit per-work-group totals
            u32 WriteTotal = 0;     // 8  — scan pass: emit the grand total (set only at
                                    //      the single-work-group bottom of the recursion,
                                    //      where the group total IS the grand total)
            u32 Pad0 = 0;           // 12

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(PrefixSumUBO));
            }
        };

        static_assert(sizeof(PrefixSumUBO) % 16 == 0,
                      "PrefixSumUBO must be 16-byte aligned for std140");
        static_assert(sizeof(PrefixSumUBO) == 16,
                      "PrefixSumUBO std140 size drifted from GLSL expectation (16 B)");

        // @brief Volumetric cloudscape raymarch parameters (issue #633),
        // uploaded at UBO_CLOUDSCAPE (53). GLSL twin: the CloudscapeData block
        // in include/CloudscapeCommon.glsl — shared by the raymarch pass, the
        // temporal resolve, and the CloudShadow_Generate compute so every
        // consumer evaluates the same field.
        struct CloudscapeUBO
        {
            glm::vec4 Layer = glm::vec4(1500.0f, 4000.0f, 1.0f / 2500.0f, 1.0f); // bottom, top, 1/(top-bottom), density scale
            glm::vec4 Field = glm::vec4(0.35f, 0.5f, 0.5f, 0.0f);                // coverage, type blend, erosion, cloud wetness
            glm::vec4 Wind = glm::vec4(0.0f);                                    // xy = accumulated wind offset (m), z = anim scale, w = time (s)
            glm::vec4 Map = glm::vec4(1.0f / 30000.0f, 64.0f, 6.0f, 0.6f);       // 1/map extent (1/m), max steps, light steps, phase g
            glm::vec4 Light = glm::vec4(1.0f, 1.0f, 0.5f, 1.0f);                 // sun scale, ambient scale, multi-scatter, powder
            glm::vec4 Misc = glm::vec4(0.0f);                                    // temporal blend, frame index, shadow strength, enabled
            glm::vec4 SunDirection = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);          // xyz toward active body, w = night blend
            glm::vec4 SunColor = glm::vec4(1.0f, 1.0f, 1.0f, 0.0f);              // rgb = colour * intensity, w = ground fade [0,1] (#2151)
            glm::vec4 Ambient = glm::vec4(0.4f, 0.5f, 0.7f, 1.0f);               // rgb = sky ambient estimate, w = a closed cover at the horizon over overhead
            glm::vec4 Cover = glm::vec4(0.0f);                                   // rgb = what a closed cover sends down, overhead; w = how closed it is [0,1]

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(CloudscapeUBO));
            }
        };

        static_assert(sizeof(CloudscapeUBO) % 16 == 0, "CloudscapeUBO must be 16-byte aligned for std140");
        static_assert(sizeof(CloudscapeUBO) == 160, "CloudscapeUBO std140 size drifted from GLSL expectation (160 B)");

        // @brief The shared MEDIA-OCCLUSION block (issues #633, #723), uploaded
        // once per frame at UBO_ATMOSPHERE_SHADING and consumed by the PBR
        // surface shaders (forward, deferred, terrain), the froxel fog scatter
        // compute, the cloud raymarch, and the volumetric-shadow generator.
        // GLSL twin: the AtmosphereShadingData block in
        // include/AtmosphereShading.glsl. A zeroed upload (default
        // construction) disables every effect it gates.
        //
        // It started as "surface weather response" (#633: wetness + the
        // top-down cloud-shadow transform). #723 widened it rather than taking
        // the last free UBO binding (83) — see the pressure note at
        // SSBO_VSM_LOCAL_LIGHTS: this block was ALREADY read by both volumetric
        // consumers, and it was already carrying a dead 64-byte
        // `CloudShadowViewProj` mat4 (declared "reserved", never written, never
        // read) that the two volumetric-shadow transforms reclaimed.
        //
        // ⚠ TWO SPACES IN ONE BLOCK, ON PURPOSE. `RelWorldToVsmTex` and
        // `Params1` are RENDER-RELATIVE (issue #429) because every consumer
        // hands them the space its fragments already carry; `VsmTexToAbsWorld`
        // is ABSOLUTE because it feeds the generator, which evaluates cloud /
        // fog density fields that are defined in absolute world space. The
        // pair is therefore NOT a matrix inverse — the names say which is which.
        struct AtmosphereShadingUBO
        {
            static constexpr u32 kVsmCascades = 2; // 0 = cloud layer, 1 = fog — mirrors VSM_CASCADE_* in the GLSL

            // Volumetric shadow map (issue #723). Cascade c occupies the
            // z-slice range [c * slicesPerCascade, (c+1) * slicesPerCascade) of
            // the shared R32F volume at TEX_VOLUMETRIC_SHADOW; these transforms
            // map into the cascade's OWN unit cube, and the sampler folds the
            // cascade offset in (see VolumetricShadowCommon.glsl).
            glm::mat4 RelWorldToVsmTex[kVsmCascades] = { glm::mat4(1.0f), glm::mat4(1.0f) }; // render-relative world -> cascade [0,1]^3
            glm::mat4 VsmTexToAbsWorld[kVsmCascades] = { glm::mat4(1.0f), glm::mat4(1.0f) }; // cascade [0,1]^3 -> ABSOLUTE world (generator)

            glm::vec4 Params0 = glm::vec4(0.0f); // x = wetness [0,1], y = cloud shadow strength [0,1],
                                                 // z = cloud shadow enabled (0/1), w = how closed the sky is [0,1] (#2359)
            glm::vec4 Params1 = glm::vec4(0.0f); // xy = shadow map center (render-relative xz), z = world size, w = 1/world size

            // Per-cascade: x = enabled (0/1), y = strength [0,1],
            // z = march step length along the light ray (metres, = cascade
            // depth / slicesPerCascade), w = unused.
            glm::vec4 VsmParams[kVsmCascades] = { glm::vec4(0.0f), glm::vec4(0.0f) };
            // x = slices per cascade, y = cascade count, z = 1 / (slices * cascades),
            // w = XY texels per cascade (the generator's own bounds check — an
            // imageSize() on a writeonly image is legal but needlessly couples
            // the kernel to the descriptor).
            glm::vec4 VsmVolume = glm::vec4(0.0f);

            // Shade between mountains (issue #2173): MountainShadeMap::Lanes, which
            // documents them. All zero switches it off.
            glm::vec4 MountainShade = glm::vec4(0.0f);
            glm::vec4 MountainShadeNear = glm::vec4(0.0f);
            glm::vec4 MountainShadeWide = glm::vec4(0.0f);
            glm::vec4 MountainShadeHeight = glm::vec4(0.0f);

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(AtmosphereShadingUBO));
            }
        };

        static_assert(sizeof(AtmosphereShadingUBO) % 16 == 0, "AtmosphereShadingUBO must be 16-byte aligned for std140");
        static_assert(sizeof(AtmosphereShadingUBO) == 400, "AtmosphereShadingUBO std140 size drifted from GLSL expectation (400 B)");

        // @brief GPU fluid solver parameters UBO (Position-Based Fluids, issue #630).
        //
        // Shared by every Fluid_*.comp pass. Uploaded once per solver step and
        // re-uploaded between constraint iterations when StepFlags.x (the
        // Jacobi ping-pong parity) changes. Kill boxes ride inline so the kill
        // pass needs no extra SSBO (kFluidMaxKillBoxes entries; Counts.w holds
        // the live count).
        struct FluidUBO
        {
            static constexpr u32 kMaxKillBoxes = 8;

            glm::vec4 BoundsMinCellSize;         // xyz = domain AABB min, w = grid cell size
            glm::vec4 BoundsMaxDt;               // xyz = domain AABB max, w = step dt
            glm::vec4 GravityH;                  // xyz = gravity, w = smoothing radius h
            glm::vec4 KernelScales;              // x = poly6 scale, y = spiky-gradient scale, z = W(deltaQ*h) (s_corr denominator), w = particle mass
            glm::vec4 PbfParams;                 // x = 1/restDensity, y = CFM epsilon, z = s_corr k, w = s_corr n
            glm::vec4 ViscosityParams;           // x = XSPH c, y = vorticity epsilon, z = max speed, w = particle radius
            glm::vec4 CouplingParams;            // x = coupling stiffness, y = impulse fixed-point scale, z = max |delta p| per iteration (kFluidMaxDeltaPFraction * h), w = Jacobi under-relaxation (kFluidJacobiRelaxation)
            glm::uvec4 GridDims;                 // xyz = grid cell counts, w = total cell count
            glm::uvec4 Counts;                   // x = max particles, y = emit count, z = body proxy count, w = kill box count
            glm::uvec4 StepFlags;                // x = Jacobi read-parity (0 = A, 1 = B), y/z/w = unused
            glm::vec4 KillBoxMin[kMaxKillBoxes]; // xyz = kill AABB min (w unused)
            glm::vec4 KillBoxMax[kMaxKillBoxes]; // xyz = kill AABB max (w unused)

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(FluidUBO));
            }
        };

        static_assert(sizeof(FluidUBO) % 16 == 0, "FluidUBO must be 16-byte aligned for std140");
        static_assert(sizeof(FluidUBO) == 416, "FluidUBO std140 size drifted from GLSL expectation (416 B)");

        // @brief Screen-space fluid rendering parameters UBO (issue #630).
        //
        // Shared by the fluid splat / smooth / composite passes. Camera
        // matrices come from the standard CameraUBO (binding 0); this block
        // carries only the fluid-specific appearance + filter tuning.
        struct FluidRenderUBO
        {
            glm::vec4 TintRadius;       // xyz = surface tint, w = particle world radius
            glm::vec4 AbsorptionParams; // xyz = Beer-Lambert absorption color, w = absorption scale
            glm::vec4 FoamParams;       // x = foam speed threshold, y = foam intensity, z/w = unused
            glm::vec4 SmoothParams;     // x = blur radius (px), y = depth falloff, z = camera near, w = camera far
            glm::vec4 ScreenParams;     // xy = viewport size (px), zw = texel size
            glm::uvec4 Counts;          // x = particle count, y = entity id (as u32), z = env cubemap bound (0/1), w = unused

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(FluidRenderUBO));
            }
        };

        static_assert(sizeof(FluidRenderUBO) % 16 == 0, "FluidRenderUBO must be 16-byte aligned for std140");
        static_assert(sizeof(FluidRenderUBO) == 96, "FluidRenderUBO std140 size drifted from GLSL expectation (96 B)");

        // @brief Forward+ clustered (froxel) light culling parameters UBO.
        //
        // The grid is a fixed-count 3D cluster grid (issue #435): X/Y screen
        // tiles scaled to the viewport, Z depth slices distributed
        // exponentially between the camera near/far planes. `Enabled` stays in
        // Params.z so the long-standing `fplus_Params.z != 0u` shader gate is
        // layout-stable across the 2D-tile -> froxel upgrade.
        //
        // Depth slice mapping (mirrored by ClusteredLighting.h helpers and
        // ForwardPlusCommon.glsl): slice = floor(log2(viewZ) * sliceScale +
        // sliceBias), where sliceScale = Z / log2(far/near) and sliceBias =
        // -Z * log2(near) / log2(far/near).
        struct ForwardPlusUBO
        {
            glm::uvec4 Params;      // x = ClusterCountX, y = ClusterCountY, z = Enabled (0/1), w = ClusterCountZ
            glm::vec4 TileScale;    // xy = clusterCount / screenSize, zw = exact screen extent
            glm::vec4 DepthSlicing; // x = sliceScale, y = sliceBias, z = zNear, w = zFar

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(ForwardPlusUBO));
            }
        };

        // @brief Distance-impostor reflection probes (issue #705). GLSL twin:
        // the ReflectionProbeData block in include/ReflectionProbes.glsl,
        // uploaded at UBO_REFLECTION_PROBES by ReflectionProbeArray. Cluster
        // fields deliberately mirror ForwardPlusUBO's shapes so the shader-side
        // cluster lookup is the same math with the same slice mapping; they are
        // duplicated (not shared) so probes keep working when Forward+ is off.
        struct ReflectionProbeUBO
        {
            static constexpr u32 MAX_PROBES = 32; // one bit per probe in the cluster mask

            struct Probe
            {
                glm::vec4 PositionRadius; // xyz = render-relative world position, w = influence radius
                glm::vec4 Params;         // x = blend distance, y = intensity, z = max finite distance (dMax), w = array layer
            };

            glm::uvec4 Counts;      // x = probe count, y = cluster grid valid (0/1), z = ClusterCountX, w = ClusterCountY
            glm::vec4 TileScale;    // xy = clusterCount / screenSize, z = ClusterCountZ (as float), w = unused
            glm::vec4 DepthSlicing; // x = sliceScale, y = sliceBias, z = zNear, w = zFar
            Probe Probes[MAX_PROBES];

            static constexpr u32 GetSize()
            {
                return static_cast<u32>(sizeof(ReflectionProbeUBO));
            }
        };
        // @brief Selection outline parameters for editor entity highlighting
        struct SelectionOutlineUBO
        {
            glm::vec4 OutlineColor{ 1.0f, 0.5f, 0.0f, 0.8f }; // rgb = color, a = opacity
            glm::vec4 TexelSize{ 0.0f };                      // xy = 1/width, 1/height, zw = unused
            i32 SelectedCount = 0;                            // Number of selected entities
            i32 OutlineWidth = 1;                             // Outline width in texels
            i32 Pad0 = 0;
            i32 Pad1 = 0;
            glm::ivec4 SelectedIDs[16] = {
                glm::ivec4{ -1 },
                glm::ivec4{ -1 },
                glm::ivec4{ -1 },
                glm::ivec4{ -1 },
                glm::ivec4{ -1 },
                glm::ivec4{ -1 },
                glm::ivec4{ -1 },
                glm::ivec4{ -1 },
                glm::ivec4{ -1 },
                glm::ivec4{ -1 },
                glm::ivec4{ -1 },
                glm::ivec4{ -1 },
                glm::ivec4{ -1 },
                glm::ivec4{ -1 },
                glm::ivec4{ -1 },
                glm::ivec4{ -1 },
            }; // 64 entity IDs packed as ivec4 (4 per vec), -1 = no entity sentinel

            static constexpr u32 MaxSelectedEntities = 64;

            static constexpr u32 GetSize()
            {
                return sizeof(SelectionOutlineUBO);
            }
        };
        // @brief GTAO (Ground Truth Ambient Occlusion) parameters
        // XeGTAO-based compute AO with HZB depth pyramid
        // Analytic sphere-proxy AO (issue #710). Mirrors the `SphereProxyAOParams`
        // block in compute/SphereProxyAO.comp — std140, so the scalar quads below
        // are grouped deliberately and NOTHING may be inserted between them
        // without re-checking the shader's field offsets.
        struct SphereProxyAOUBO
        {
            glm::vec2 NDCToViewMul{ 1.0f }; // Projection unpack (2/proj[0][0], 2/proj[1][1])
            glm::vec2 NDCToViewAdd{ 0.0f }; // Projection unpack (-1/proj[0][0], -1/proj[1][1])

            i32 ScreenWidth = 0;
            i32 ScreenHeight = 0;
            i32 ProxyCount = 0; // Live entries in Proxies below
            i32 DebugView = 0;  // 1 = write the proxy term alone, not the product

            f32 Strength = 1.0f;             // Blend of the proxy term into the AO buffer
            f32 DepthLinearizeA = 0.0f;      // proj[2][2]
            f32 DepthLinearizeB = 0.0f;      // proj[3][2]
            f32 InfluenceRadiusScale = 4.0f; // Binning + windowing cutoff, in proxy radii

            // World-to-view for the bound normals; identity when they are already
            // view space (the forward path) — same contract as GTAOUBO::ViewMatrix.
            glm::mat4 ViewMatrix{ 1.0f };

            // xyz = VIEW-space centre, w = radius. Fixed length: the array is part
            // of the block, so its size is the shader's compile-time constant
            // OLO_SPA_MAX_PROXIES and the two must agree.
            std::array<glm::vec4, 128> Proxies{};

            // APPENDED AFTER the array, not inserted before it: every field above
            // has an offset the shader's block layout depends on, and Proxies is
            // 2 KB of it. x = the accumulated-occlusion ceiling, yzw reserved.
            glm::vec4 CombineParams{ 1.0f, 0.0f, 0.0f, 0.0f };

            // What stands on the ground under a closed sky (#2359): x = how many of Boxes are
            // live, y = how closed the sky is [0,1], zw reserved. Three vec4 a box, in view
            // space: AmbientOccluders::Packed.
            glm::vec4 BoxParams{ 0.0f };
            std::array<glm::vec4, 3 * 256> Boxes{};

            static constexpr u32 GetSize()
            {
                return sizeof(SphereProxyAOUBO);
            }
        };
        static_assert(SphereProxyAOUBO::GetSize() == 14480u,
                      "SphereProxyAOUBO must stay std140-compatible with SphereProxyAO.comp's "
                      "SphereProxyAOParams block");

        struct GTAOUBO
        {
            glm::vec2 NDCToViewMul; // Projection unpack (2/proj[0][0], -2/proj[1][1])
            glm::vec2 NDCToViewAdd; // Projection unpack (-1/proj[0][0], 1/proj[1][1])

            glm::vec2 NDCToViewMul_x_PixelSize; // NDCToViewMul * (1/width, 1/height)
            f32 EffectRadius = 0.5f;            // World-space AO radius
            f32 EffectFalloffRange = 0.615f;    // Relative falloff distance

            f32 RadiusMultiplier = 1.457f;      // Internal radius scaling
            f32 FinalValuePower = 2.2f;         // AO contrast curve
            f32 DenoiseBlurBeta = 1.2f;         // Edge-sensitivity for denoise
            f32 SampleDistributionPower = 2.0f; // Sample distance distribution curve

            f32 ThinOccluderCompensation = 0.0f; // Compensate thin geometry halos
            f32 DepthMIPSamplingOffset = 3.3f;   // HZB mip selection offset
            i32 NoiseIndex = 0;                  // Temporal noise frame index
            f32 DepthLinearizeA = 0.0f;          // proj[2][2]: depth linearization coeff A

            glm::vec2 HZBUVFactor{ 1.0f }; // viewportSize / hzbSize
            i32 ScreenWidth = 0;
            i32 ScreenHeight = 0;

            i32 DenoiseEnabled = 1;     // Enable/disable spatial denoise
            i32 DenoisePasses = 4;      // Number of bilateral blur passes
            f32 DepthLinearizeB = 0.0f; // proj[3][2]: depth linearization coeff B
            i32 DebugView = 0;          // 0 = off, 1 = AO only

            glm::mat4 ViewMatrix{ 1.0f }; // Camera view matrix — transforms world-space normals to view-space

            // Variable Rate Compute Shading (issue #683).
            // x = consume the per-tile rate image, y = paint the rate heatmap
            // into the AO term instead of the AO, zw reserved.
            //
            // APPENDED, never inserted. GTAO_Denoise.comp declares a SHORTER
            // PREFIX of this same `GTAOParams` block — std140 allows that, and
            // it is why UBO_GTAO_DENOISE (60) exists as a separate block rather
            // than as extra members here. Inserting a member above would
            // relayout every field the denoise shader reads, silently, with no
            // build error (glsl-shaders.md §8.2).
            glm::ivec4 VRCSParams{ 0 };

            // The dynamic render scale's bounds (#1537): xy = the rendered
            // corner [0, bounds) of the depth and normal targets, (1, 1)
            // unscaled; zw reserved. Horizon samples clamp to it. Appended,
            // for the same reason as VRCSParams.
            glm::vec4 RenderBounds{ 1.0f, 1.0f, 0.0f, 0.0f };

            // Wide-horizon sky occlusion (#2359): x = world-space wide radius
            // (0 = disabled), y = falloff range, z = thin-occluder compensation,
            // w = weight. Appended after RenderBounds so GTAO_Denoise.comp's
            // shorter prefix is unaffected.
            glm::vec4 WideAOParams{ 0.0f, 0.70f, 0.0f, 1.0f };
            glm::vec4 WideUp{ 0.0f, 1.0f, 0.0f, 0.0f }; // xyz = the world's up in view space, w reserved

            static constexpr u32 GetSize()
            {
                return sizeof(GTAOUBO);
            }
        };
        static_assert(sizeof(GTAOUBO) % 16 == 0, "GTAOUBO must be 16-byte aligned for std140");

        // @brief Variable Rate Compute Shading classification params (issue #683).
        // GLSL twin: the `ShadingRateParams` block in
        // OloEditor/assets/shaders/compute/VRCSClassify.comp.
        //
        // Bound at UBO_USER_0 (binding 7), the shared PASS-LOCAL slot, exactly
        // like DDGIPassDataUBO — and for the same reason. The engine has ONE
        // uniform-buffer binding left below the GL 4.6 minimum of 84
        // (UBO_BINDING_LIMIT is 83); #707 and #715 both recorded the decision
        // not to spend it, and a per-dispatch parameter block for a classifier
        // that uploads immediately before its own dispatch has no claim on it
        // either. Nothing else in that dispatch reads binding 7.
        //
        // It lives in this header rather than beside the classifier so
        // ShaderUBOSizeConsistencyTest can name its C++ twin — an unlisted
        // block is SKIPPED by that test rather than failed.
        struct ShadingRateUBO
        {
            glm::ivec4 ScreenAndTiles{ 0 }; //  0 — xy = viewport pixels, zw = tile grid
            // x = relative depth range a tile may span and still coarsen,
            // y = normal spread (1 - |mean normal|), z = relative luminance
            // range, w = the tolerance multiplier the tighter 4x4 test applies
            // to all three.
            glm::vec4 Thresholds{ 0.0f }; // 16
            // x = DepthLinearizeA (proj[2][2]), y = DepthLinearizeB (proj[3][2]),
            // z = a previous-frame colour texture is bound, w = 4x4 is allowed.
            glm::vec4 ClassifyControl{ 0.0f }; // 32

            static constexpr u32 GetSize()
            {
                return sizeof(ShadingRateUBO);
            }
        };
        static_assert(sizeof(ShadingRateUBO) % 16 == 0, "ShadingRateUBO must be 16-byte aligned for std140");
        static_assert(sizeof(ShadingRateUBO) == 48, "ShadingRateUBO std140 size drifted from GLSL expectation (48 B)");
        // @brief Jump Flood Algorithm parameters for selection outline rendering
        // Used by JFA init, propagation, and composite passes
        struct JumpFloodUBO
        {
            glm::vec4 TexelSize{ 0.0f };                      // xy = 1/width, 1/height
            glm::vec4 OutlineColor{ 1.0f, 0.5f, 0.0f, 0.8f }; // rgb = color, a = opacity
            f32 OutlineThicknessInner = 0.002f;               // smoothstep inner edge
            f32 OutlineThicknessOuter = 0.004f;               // smoothstep outer edge
            i32 Step = 1;                                     // current JFA step size
            i32 Pad0 = 0;

            static constexpr u32 GetSize()
            {
                return sizeof(JumpFloodUBO);
            }
        };

        // @brief L2 spherical-harmonics coefficients for one IBL probe.
        // Used by the SH-based irradiance generator (IBL diffuse path) when
        // IBLConfiguration::UseSphericalHarmonics is enabled, and reusable by
        // any single-probe SH shader that wants a 9-coefficient lookup.
        // Layout mirrors SHCoefficients::ToGPULayout: 9 vec4 (= 144 B).
        // The first element's .w stores the validity flag (1.0 = valid).
        struct SHCoefficientsUBO
        {
            glm::vec4 Coefficients[9] = {};

            static constexpr u32 GetSize()
            {
                return sizeof(SHCoefficientsUBO);
            }
        };
    } // namespace UBOStructures

    // =============================================================================
    // FORWARD+ LIGHT CULLING GPU STRUCTURES
    // =============================================================================

    // @brief GPU-packed point light for Forward+ SSBO (matches GLSL std430 layout).
    // ShadowAndAttenuation.x carries the light's base shadow-atlas entry as a float
    // (-1 = no shadow) so the clustered shading path can attenuate by the atlas
    // (issue #435 — tile-culled lights used to be shadowless).
    // ShadowAndAttenuation.y carries the component's quadratic attenuation
    // coefficient so the clustered path evaluates the SAME falloff as the
    // brute-force MultiLightUBO path (calculateAttenuation with constant=1,
    // linear=0) — the paths must agree photometrically.
    struct GPUPointLight
    {
        glm::vec4 PositionAndRadius;    // xyz = world position, w = range/radius
        glm::vec4 ColorAndIntensity;    // xyz = color, w = intensity
        glm::vec4 ShadowAndAttenuation; // x = base atlas entry (float, -1 = none), y = quadratic attenuation coefficient, z/w = reserved
    };

    // @brief GPU-packed spot light for Forward+ SSBO (matches GLSL std430 layout)
    struct GPUSpotLight
    {
        glm::vec4 PositionAndRadius; // xyz = world position, w = range/radius
        glm::vec4 DirectionAndAngle; // xyz = direction, w = cos(outerAngle)
        glm::vec4 ColorAndIntensity; // xyz = color, w = intensity
        glm::vec4 SpotParams;        // x = cos(innerAngle), y = quadratic attenuation coefficient, z = atlas entry (float, -1 = none), w = 0
    };

    // @brief GPU-packed sphere area light for Forward+ SSBO (matches GLSL std430 layout)
    // The Karis 2013 representative-point technique consumes Position + Radius for
    // specular and uses Range for the standard distance falloff.
    struct GPUSphereAreaLight
    {
        glm::vec4 PositionAndRadius; // xyz = world position, w = emitter sphere radius
        glm::vec4 ColorAndIntensity; // xyz = color, w = intensity
        glm::vec4 RangeAndPadding;   // x = range (falloff), y = base atlas entry (float, -1 = none), z/w = reserved
    };

    static_assert(sizeof(GPUPointLight) == 48, "GPUPointLight must be 48 bytes for std430");
    static_assert(sizeof(GPUSpotLight) == 64, "GPUSpotLight must be 64 bytes for std430");
    static_assert(sizeof(GPUSphereAreaLight) == 48, "GPUSphereAreaLight must be 48 bytes for std430");

    // -------------------------------------------------------------------------
    // Forward+ light-index packing
    //
    // LightCulling.comp packs a 2-bit type tag in the top bits of each tile's
    // light index; ForwardPlusCommon.glsl reads it back. Mirrored here so C++
    // code, tests, and shaders share a single source of truth.
    //
    //   bits 31..30 — type tag
    //   bits 29..0  — index into the corresponding SSBO
    //
    // The legacy single-bit spot encoding (0x80000000) maps to tag SPOT (= 2),
    // so any shader that hasn't been recompiled keeps shading correctly until
    // a sphere-area light appears in the tile.
    // -------------------------------------------------------------------------
    namespace ForwardPlusLightIndex
    {
        inline constexpr u32 TYPE_TAG_SHIFT = 30u;
        inline constexpr u32 TYPE_TAG_POINT = 0u << TYPE_TAG_SHIFT;
        inline constexpr u32 TYPE_TAG_SPHERE_AREA = 1u << TYPE_TAG_SHIFT;
        inline constexpr u32 TYPE_TAG_SPOT = 2u << TYPE_TAG_SHIFT;
        inline constexpr u32 TYPE_TAG_MASK = 0xC0000000u;
        inline constexpr u32 INDEX_MASK = 0x3FFFFFFFu;

        static_assert(TYPE_TAG_SPOT == 0x80000000u,
                      "Spot tag must keep the legacy 0x80000000 high-bit encoding");
        static_assert((TYPE_TAG_POINT | TYPE_TAG_SPHERE_AREA | TYPE_TAG_SPOT) == 0xC0000000u,
                      "Type tags must occupy only the top two bits");
        static_assert(INDEX_MASK == (1u << TYPE_TAG_SHIFT) - 1u,
                      "Index mask must cover all bits below the tag");
    } // namespace ForwardPlusLightIndex

    // Alignment/size checks for terrain UBO structs (must match GLSL std140 layout)
    static_assert(sizeof(UBOStructures::TerrainUBO) % 16 == 0, "TerrainUBO size must be 16-byte aligned for std140");
    static_assert(sizeof(UBOStructures::TerrainCullUBO) % 16 == 0, "TerrainCullUBO size must be 16-byte aligned for std140");
    static_assert(sizeof(UBOStructures::TerrainCullUBO) == 160, "TerrainCullUBO unexpected size — update include/TerrainCullParams.glsl");
    static_assert(sizeof(UBOStructures::BrushPreviewUBO) % 16 == 0, "BrushPreviewUBO size must be 16-byte aligned for std140");
    static_assert(sizeof(UBOStructures::FoliageUBO) % 16 == 0, "FoliageUBO size must be 16-byte aligned for std140");
    // 144 before issue #715 appended the three virtual-texture vec4s (-> 192);
    // slices 3+4 appended VTParams3 and the 64-sector x 2-vec4 adaptive table
    // (-> 2256); #1336 appended the ambient-ladder vec4 (-> 2272); #1721 the
    // two-scale layer sampling and macro-map vec4s (-> 2304), #1733 PatchMorph (-> 2320), #2173 ReliefParams and OpenGround (-> 2352), #2359 Overcast (-> 2368). Bumping this is
    // only half the edit: the GLSL block lives in
    // include/TerrainParamsBlock.glsl and is declared ONCE for all eight
    // terrain shaders (see that file for why).
    static_assert(sizeof(UBOStructures::TerrainUBO) == 2368, "TerrainUBO unexpected size — update include/TerrainParamsBlock.glsl");
    static_assert(sizeof(UBOStructures::BrushPreviewUBO) == 32, "BrushPreviewUBO unexpected size — update GLSL layout");
    // 48 before issue #433 appended the two impostor vec4s (-> 80); #1233
    // appended MeshParams and MeshViewPos (-> 112); #1234 appended the four
    // leaf-material vec4s (-> 176). Every foliage shader declares the block
    // WHOLE — including the vec4s it does not read — so a field appended for
    // one of them cannot land at a different offset in another, and this
    // assertion is what catches a C++ lane that never reached the GLSL side.
    // ... and #1238 appended the interaction params lane plus the 16-slot
    // influence array (-> 1312). The array is why this number jumped: four
    // vec4 per slot, sized from kFoliageInteractionSlots so the C++ block,
    // include/FoliageParams.glsl and the CPU field cannot disagree about how
    // many influences one frame carries. #2165 appended the three snow lanes.
    static_assert(sizeof(FoliageInteractionSlot) == 64, "FoliageInteractionSlot must stay four std140 vec4");
    static_assert(sizeof(UBOStructures::FoliageUBO) == 1408, "FoliageUBO unexpected size — update GLSL layout");
    static_assert(sizeof(UBOStructures::DecalUBO) % 16 == 0, "DecalUBO size must be 16-byte aligned for std140");
    static_assert(sizeof(UBOStructures::DecalUBO) == 176, "DecalUBO unexpected size — update GLSL layout");
    static_assert(sizeof(UBOStructures::LightProbeVolumeUBO) % 16 == 0, "LightProbeVolumeUBO size must be 16-byte aligned for std140");
    static_assert(sizeof(UBOStructures::LightProbeVolumeUBO) == 80, "LightProbeVolumeUBO unexpected size — update GLSL layout");
    static_assert(sizeof(UBOStructures::LightmapUBO) % 16 == 0, "LightmapUBO size must be 16-byte aligned for std140");
    static_assert(sizeof(UBOStructures::LightmapUBO) == 16, "LightmapUBO unexpected size — update GLSL layout");
    static_assert(sizeof(UBOStructures::WaterUBO) % 16 == 0, "WaterUBO size must be 16-byte aligned for std140");
    // 288 until issue #967 appended WakeFieldParams / WakeFieldParams2; 320 until
    // #968 appended WakeShapeParams + WakeHulls[80] for the wake SHAPE; 1616
    // until #969 appended FFTCascadeParams for the band-limited cascades; 1632
    // until #1033 appended ShoreParams / ShoreParams2 for the shore transform.
    // 104 vec4 = 1664 B, comfortably under the 16 KB std140 block ceiling — and
    // an ARRAY rather than a block of its own precisely because the engine has
    // exactly one UBO binding left below UBO_BINDING_LIMIT.
    // The trailing `+ 3u` is issue #1034's: RainRippleParams, RainRippleParams2
    // and FoamFieldParams. Every one of them is declared in ALL FIVE water
    // shader stages, so a member added here without updating them is a link
    // error rather than a silent mismatch — see the block's own comments.
    // The trailing `+ 2u` is issue #1035's: ProjectedGridParams and
    // ProjectedGridParams2, appended after the hull array.
    static_assert(sizeof(UBOStructures::WaterUBO) ==
                      (21u + 1u + 2u + 3u + WaterWake::kHullVec4Count + 2u) * sizeof(glm::vec4),
                  "WaterUBO no longer matches its own field list -- a member was added without "
                  "updating this expression");
    static_assert(sizeof(UBOStructures::WaterUBO) == 1744, "WaterUBO unexpected size -- update GLSL layout");
    static_assert(sizeof(UBOStructures::WaterDisturbanceUBO) % 16 == 0,
                  "WaterDisturbanceUBO size must be 16-byte aligned for std140");
    // 96 B header + kMaxSplatsPerFrame (96) * 32 B per capsule splat. The header
    // grew from 48 to 96 with issue #1034's foam-advection fields, which also
    // moved the splat array's offset — both sides changed together, and
    // WaterFoamAdvectionTest pins every offset in it.
    static_assert(sizeof(UBOStructures::WaterDisturbanceUBO) == 3168,
                  "WaterDisturbanceUBO unexpected size -- update WaterDisturbance_Update.comp");
    static_assert(sizeof(UBOStructures::ForwardPlusUBO) % 16 == 0, "ForwardPlusUBO size must be 16-byte aligned for std140");
    static_assert(sizeof(UBOStructures::ForwardPlusUBO) == 48, "ForwardPlusUBO unexpected size — update GLSL layout");
    static_assert(sizeof(UBOStructures::PBRMaterialUBO) % 16 == 0, "PBRMaterialUBO size must be 16-byte aligned for std140");
    // 96 -> 144: three uvec4 of per-material heap offsets (issue #691).
    // 144 -> 176: the physical transmission / IOR / volume scalars (issue #970),
    // INSERTED BEFORE those heap-offset lanes so they stay trailing.
    // 176 -> 192: the material kind + skin profile lanes (issue #1231), which
    // took the two spare pads and added one vec4 -- again BEFORE the heap
    // offsets, for the same reason.
    // Every .glsl declaring PBRMaterialUBO must gain the matching eight
    // trailing scalars AND keep `uvec4 u_MaterialHeapOffsets[3];` last — this
    // assert is what stops the C++ and GLSL layouts drifting, which std140
    // would otherwise punish by silently shifting every field after the
    // divergence.
    // 336 since issue #1244 inserted its FOUR ocular lanes (272 since #1245's
    // oral-surface lane; 256 since #1243's
    // layered-specular lane; 240 since #1242's two thin-region transmission
    // lanes plus the thickness-map flag, heap offset and padding; 192 since
    // #1231; 160 before it). #1243's per-draw detail strength took over #1242's
    // explicit pad rather than growing the block again, so that feature cost
    // exactly one vec4 and #1245 costs exactly one more.
    // INSERTED in front of the heap offsets, never appended after them, for the
    // reason the HeapOffsets assert below states.
    static_assert(sizeof(UBOStructures::PBRMaterialUBO) == 336, "PBRMaterialUBO unexpected size — update GLSL layout");
    static_assert(offsetof(UBOStructures::PBRMaterialUBO, WetSurface) == 92);
    static_assert(offsetof(UBOStructures::PBRMaterialUBO, TransmissionFactor) == 96,
                  "PBRMaterialUBO transmission block must start at 96 B — GLSL mirrors assume it");
    // The #1231 material-kind / skin-profile group sits between the physical
    // block and the heap offsets, for the same reason #970's does: the offsets
    // stay LAST and everything else is inserted in front of them.
    // 120, not 128: the first two lanes of the #1231 group TOOK OVER the block's
    // two spare pads rather than being appended after them, so the group starts
    // where Pad0 used to sit and only grows the block by one vec4.
    static_assert(offsetof(UBOStructures::PBRMaterialUBO, MaterialKind) == 120,
                  "PBRMaterialUBO material-kind group must start at 120 B — GLSL mirrors assume it");
    // The #1242 transmission group, between the #1231 group and the offsets.
    // 144 is 16-byte aligned, which is WHY these two may be genuine vec4s while
    // the sigma and the specular tint above had to be bare scalars: on this
    // boundary std140 inserts nothing. Asserted because the alignment is the
    // whole argument — move this group by 4 bytes and std140 silently pads in
    // front of it, shifting every field after.
    static_assert(offsetof(UBOStructures::PBRMaterialUBO, SkinTransmitScatter) == 144,
                  "PBRMaterialUBO transmission lanes must start at 144 B, on a 16-byte boundary — GLSL mirrors assume it");
    // The #1243 layered-specular lane, inserted between the #1242 group and the
    // four trailing scalars. 176 is 16-byte aligned for the same reason 144 is,
    // and asserted for the same reason: the alignment IS the argument.
    static_assert(offsetof(UBOStructures::PBRMaterialUBO, SkinSpecularLane) == 176,
                  "PBRMaterialUBO layered-specular lane must start at 176 B, on a 16-byte boundary — GLSL mirrors assume it");
    // 208, not 192, since #1243 inserted one vec4 in front of the offsets. The
    // offsets stay TRAILING — that is the invariant this assert protects, not
    // the particular number — because include/BindlessHeap.glsl and
    // CommandDispatch::WriteMaterialHeapOffsets both index them as the last
    // block and a slot-based shader declares only the prefix ending before them.
    // The #1245 oral lane, inserted between the #1243 lane and the four
    // trailing scalars. 192 is 16-byte aligned for the reason 176 and 144 are,
    // and asserted for their reason: the alignment IS the argument.
    static_assert(offsetof(UBOStructures::PBRMaterialUBO, SkinOralLane) == 192,
                  "PBRMaterialUBO oral-surface lane must start at 192 B, on a 16-byte boundary — GLSL mirrors assume it");
    // The #1244 ocular lanes, inserted between the #1245 lane and the four
    // trailing scalars. Three consecutive 16-byte-aligned vec4s, asserted
    // individually rather than as a size: an assert on the block size alone
    // passes when two lanes are swapped, and a swapped cornea/iris pair is
    // exactly the failure #1288 is the receipt for — silent, one path, and it
    // reads as "slightly off" rather than as broken.
    static_assert(offsetof(UBOStructures::PBRMaterialUBO, SkinOcularCorneaLane) == 208,
                  "PBRMaterialUBO ocular cornea lane must start at 208 B — GLSL mirrors assume it");
    static_assert(offsetof(UBOStructures::PBRMaterialUBO, SkinOcularIrisLane) == 224,
                  "PBRMaterialUBO ocular iris lane must start at 224 B — GLSL mirrors assume it");
    static_assert(offsetof(UBOStructures::PBRMaterialUBO, SkinOcularResponseLane) == 240,
                  "PBRMaterialUBO ocular response lane must start at 240 B — GLSL mirrors assume it");
    static_assert(offsetof(UBOStructures::PBRMaterialUBO, SkinOcularTintLane) == 256,
                  "PBRMaterialUBO ocular tint lane must start at 256 B — GLSL mirrors assume it");
    static_assert(offsetof(UBOStructures::PBRMaterialUBO, HeapOffsets) == 288,
                  "PBRMaterialUBO heap offsets must stay trailing at 288 B (issue #691 lane layout, +16 B from #1243, +16 B from #1245, +64 B from #1244)");
    static_assert(sizeof(UBOStructures::SelectionOutlineUBO) % 16 == 0, "SelectionOutlineUBO size must be 16-byte aligned for std140");
    static_assert(sizeof(UBOStructures::SelectionOutlineUBO) == 304, "SelectionOutlineUBO unexpected size — update GLSL layout");
    static_assert(sizeof(UBOStructures::GTAOUBO) % 16 == 0, "GTAOUBO size must be 16-byte aligned for std140");
    // 224 since issue #2359 appended WideAOParams and WideUp (was 192 after #1537,
    // 176 after #683, 160 originally). Appended, never inserted —
    // GTAO_Denoise.comp declares a shorter PREFIX of the same GTAOParams block,
    // so an insertion would relayout every field it reads with no build error.
    static_assert(sizeof(UBOStructures::GTAOUBO) == 224, "GTAOUBO unexpected size — update GLSL layout");
    static_assert(sizeof(UBOStructures::JumpFloodUBO) % 16 == 0, "JumpFloodUBO size must be 16-byte aligned for std140");
    static_assert(sizeof(UBOStructures::JumpFloodUBO) == 48, "JumpFloodUBO unexpected size — update GLSL layout");
    static_assert(sizeof(UBOStructures::SHCoefficientsUBO) % 16 == 0, "SHCoefficientsUBO size must be 16-byte aligned for std140");
    static_assert(sizeof(UBOStructures::SHCoefficientsUBO) == 144, "SHCoefficientsUBO unexpected size — update GLSL layout (expect 9 vec4)");

    // Standardized shader binding layout for consistent resource sharing
    // across all shaders in the engine. This ensures efficient data sharing
    // and eliminates binding conflicts.
    class ShaderBindingLayout
    {
      public:
        // =============================================================================
        // UNIFORM BUFFER OBJECT (UBO) BINDINGS
        // =============================================================================

        static constexpr u32 UBO_CAMERA = 0; // Camera matrices (view, projection, etc.)
        // Binding 1 was freed when the legacy single-light LightUBO was retired
        // (all lighting flows through UBO_MULTI_LIGHTS at binding 5); it now
        // carries the scene lightmap parameters (issue #439).
        static constexpr u32 UBO_LIGHTMAP = 1; // Baked lightmap parameters (issue #439)
        static constexpr u32 UBO_MATERIAL = 2; // Material properties
        // Binding 3 was UBO_MODEL / ModelMatrices; per-draw transforms now live in the
        // InstanceBuffer SSBO (SSBO_INSTANCE_DATA). Only mesh particles still use it.
        static constexpr u32 UBO_PARTICLE_MESH_INSTANCE = 3; // MeshParticleInstance (Particle_Mesh*.glsl)
        static constexpr u32 UBO_ANIMATION = 4;              // Animation/bone matrices
        static constexpr u32 UBO_MULTI_LIGHTS = 5;           // Multi-light buffer for advanced lighting
        static constexpr u32 UBO_SHADOW = 6;                 // Shadow mapping matrices and parameters
        static constexpr u32 UBO_USER_0 = 7;                 // User-defined buffer 0 (PostProcess)
        static constexpr u32 UBO_USER_1 = 8;                 // User-defined buffer 1 (MotionBlur)
        static constexpr u32 UBO_SSAO = 9;                   // SSAO parameters
        static constexpr u32 UBO_TERRAIN = 10;               // Terrain parameters (height scale, world size, etc.)
        static constexpr u32 UBO_BRUSH_PREVIEW = 11;         // Brush preview overlay for terrain editing
        static constexpr u32 UBO_FOLIAGE = 12;               // Foliage instance rendering parameters
        static constexpr u32 UBO_SNOW = 13;                  // Snow rendering parameters
        // Subsurface-scattering pass parameters. SHARED by two passes that can
        // never appear in one shader: SSS_Blur.glsl's `SSSParams` (snow's
        // wrap-lighting blur) and SkinDiffusion.glsl's `SkinDiffusionParams`
        // (issue #1241). The uniform-buffer namespace is full at 0..83, so a
        // new pass-local block has no number of its own left to claim; see the
        // IsKnownUBO arm for this binding.
        static constexpr u32 UBO_SSS = 14;                  // SSS blur parameters
        static constexpr u32 UBO_WIND = 15;                 // Wind system parameters
        static constexpr u32 UBO_SNOW_ACCUMULATION = 16;    // Snow accumulation clipmap parameters
        static constexpr u32 UBO_FOG = 17;                  // Fog & atmospheric scattering parameters
        static constexpr u32 UBO_PRECIPITATION = 18;        // Precipitation system parameters
        static constexpr u32 UBO_PRECIPITATION_SCREEN = 19; // Precipitation screen-space effects (streaks + lens)
        static constexpr u32 UBO_FOG_VOLUMES = 20;          // Local fog volume data (array of volumes)
        static constexpr u32 UBO_DECAL = 21;                // Decal projection parameters
        static constexpr u32 UBO_LIGHT_PROBES = 22;         // Light probe volume parameters
        static constexpr u32 UBO_WATER = 23;                // Water surface rendering parameters
        static constexpr u32 UBO_SHADER_GRAPH = 24;         // Shader graph user parameters
        static constexpr u32 UBO_FORWARD_PLUS = 25;         // Forward+ tile-based culling parameters
        static constexpr u32 UBO_BOOT = 26;                 // Boot/warmup shader progress data
        static constexpr u32 UBO_SELECTION_OUTLINE = 27;    // Selection outline parameters (editor)
        static constexpr u32 UBO_GTAO = 28;                 // GTAO (Ground Truth AO) parameters
        static constexpr u32 UBO_JUMP_FLOOD = 29;           // Jump Flood Algorithm parameters (editor)
        static constexpr u32 UBO_DEFERRED_LIGHTING = 30;    // Deferred lighting composition controls
        static constexpr u32 UBO_ANIMATION_PREV = 31;       // Previous-frame bone matrices (Deferred G-Buffer per-bone velocity)
        static constexpr u32 UBO_TAA = 32;                  // Temporal Anti-Aliasing parameters
        static constexpr u32 UBO_DRS = 33;                  // Dynamic Resolution Scaling bounds
        static constexpr u32 UBO_PREVIEW = 34;              // Content-browser asset thumbnail preview (matrices + material factors)
        static constexpr u32 UBO_SH_COEFFICIENTS = 35;      // L2 spherical-harmonics coefficients (9 vec4) for SH-based IBL irradiance
        // 36 is free: the Preetham sky had it until #2190.
        static constexpr u32 UBO_UNDERWATER = 37;         // Underwater fog parameters (camera-below-water tint, water-ocean.md §7.2)
        static constexpr u32 UBO_SSR = 38;                // Screen-space reflections parameters (camera matrices + ray-march settings)
        static constexpr u32 UBO_STAR_NEST_SKY = 39;      // Star Nest raymarched nebula sky parameters (StarNestSkyUBO, 4 vec4)
        static constexpr u32 UBO_SSGI = 40;               // Screen-space global illumination parameters (camera matrices + hemisphere ray-march settings)
        static constexpr u32 UBO_CONTACT_SHADOW = 41;     // Screen-space contact shadows parameters (camera matrices + toward-light dir + ray-march settings)
        static constexpr u32 UBO_MOTION_BLUR_PARAMS = 42; // Motion-blur per-pass flags (hasVelocity gate: per-pixel velocity vs camera-only reconstruction)
        static constexpr u32 UBO_PLANAR_REFLECTION = 43;  // Planar-reflection mirror view-projection + plane/enable params (sampled by Water.glsl)
        static constexpr u32 UBO_UPSCALER = 44;           // Spatial upscaler / CAS·RCAS sharpening params (sharpness + texel size) — PostProcess_CAS.glsl / PostProcess_RCAS.glsl
        static constexpr u32 UBO_EASU = 45;               // FSR1 EASU upscale constants (input/output size + tap texel + DRS bounds) — PostProcess_EASU.glsl
        static constexpr u32 UBO_FROXEL_FOG = 46;         // Froxel volumetric fog params (volume dims, depth slicing, temporal reprojection — issue #435)
        static constexpr u32 UBO_FLUID = 47;              // GPU fluid solver params (PBF kernels, grid dims, Jolt coupling — issue #630)
        static constexpr u32 UBO_FLUID_RENDER = 48;       // Screen-space fluid rendering params (tint, absorption, foam, smoothing — issue #630)
        static constexpr u32 UBO_VIRTUAL_DRAW = 49;       // Virtualized-geometry per-MDI-call draw info: instance index + command segment base (issue #629)
        static constexpr u32 UBO_VIRTUAL_DEBUG = 50;      // Virtualized-geometry debug-visualization mode (cluster/LOD/overdraw) — issue #629
        static constexpr u32 UBO_DDGI = 51;               // Realtime DDGI probe volume params (bounds, grid, hysteresis, hybrid blend — issue #632)
        static constexpr u32 UBO_ATMOSPHERE_SKY = 52;     // The computed sky, day and night (AtmosphereSkyUBO, 872 vec4 — issues #633, #2190)
        static constexpr u32 UBO_CLOUDSCAPE = 53;         // Volumetric cloudscape raymarch params (CloudscapeUBO — issue #633)
        static constexpr u32 UBO_ATMOSPHERE_SHADING = 54; // Surface weather response: wetness + cloud-shadow map transform + enables (AtmosphereShadingUBO — issue #633)
        static constexpr u32 UBO_IMPOSTOR_BAKE = 55;      // Octahedral impostor atlas bake params (view-proj + center/radius/cutoff/tint — issue #433)
        static constexpr u32 UBO_AUTO_EXPOSURE = 72;      // (was 58 until the #705 reflection-probe
                                                          // block claimed 58 on master — moved on merge;
                                                          // GLSL twins in the two AutoExposure*.comp files
                                                          // move with it)        // Auto-exposure metering/adaptation params (AutoExposureUBO — issue #691: the histogram/average computes' former bare uniforms, which the Vulkan SPIR-V route cannot express)
        static constexpr u32 UBO_HZB = 59;                // HZB downsample-batch params (HZBParamsUBO — issue #691: HZB.comp's former "push-constant-style" bare uniforms; refilled per 4-mip batch)
        static constexpr u32 UBO_GTAO_DENOISE = 60;       // GTAO denoise direction (GTAODenoiseUBO — issue #691: the per-ping-pong-pass blur axis; NOT folded into UBO_GTAO 28, whose GLSL block is declared at two different lengths across GTAO.comp / GTAO_Denoise.comp)
        // The compute bare-uniform sweep (issue #691). Every one of
        // these replaces a set of default-block `uniform` declarations that the
        // Vulkan SPIR-V route rejects outright and whose ComputeShader::Set*
        // feeders are a no-op there. See the UBOStructures twins above for the
        // exact member lists and which shaders share which block.
        static constexpr u32 UBO_PARTICLE_SIM = 61;  // GPU particle simulate/emit/compact params (GPUParticleParamsUBO)
        static constexpr u32 UBO_WIND_GENERATE = 62; // Wind volume GENERATION params (WindGenerateUBO) — the producer side; UBO_WIND (15) is what consumers sample
        // 63, 64 and 65 are deliberately skipped in the UNIFORM-BUFFER
        // namespace: they are SSBO_BONE_PULL (63), TEX_DDGI_VISIBILITY (64) and
        // TEX_VSM_PHYSICAL (65 since #702; this comment used to say
        // TEX_SHADER_GRAPH_0, which has since moved twice and now sits at 67).
        // The backend maps each resource kind with its own
        // VK_SPIRV_RESOURCE_TYPE_* mask (VulkanPipelineBuilder::
        // BuildBindingMappings), so a cross-namespace reuse is legal — but the
        // A2 note above earned the habit of keeping engine slots numerically
        // unique across namespaces where there is room.
        //
        // THAT ROOM IS GONE ABOVE ~62, and pretending otherwise would be worse
        // than saying so: UBOs now run to 82 and textures must stay under 80
        // (the GL 4.6 combined-unit minimum), so EVERY remaining texture number
        // collides with some UBO or SSBO. TEX_VSM_PHYSICAL (65) already shares
        // its number with SSBO_TERRAIN_NODE_BOUNDS, and #723's
        // TEX_VOLUMETRIC_SHADOW (66) shares its with UBO_SNOW_COMPUTE. The rule
        // that still holds — and the only one A2 was ever really about — is the
        // WITHIN-SHADER one: no single shader may use the same number in two
        // namespaces, because Vulkan's single-set model collapses them. Check
        // the include tree, not the table.
        // Water-disturbance field update params (WaterDisturbanceUBO, issue
        // #967) — the compute's window/decay header plus its fixed-size splat
        // array. One of the three numbers the note above reserved out of the
        // UNIFORM-BUFFER namespace; the SSBO namespace is full at 0..83, so
        // this is the only kind of binding left to claim.
        //
        // The within-shader rule is what actually has to hold, and it does:
        // WaterDisturbance_Update.comp declares this block and nothing else at
        // 63 — it has no SSBO at all, and its only other resource is storage
        // image unit 0, which lives in the rebased image namespace.
        // SSBO_BONE_PULL (63) is a Vulkan-only vertex-pull stream that no
        // compute shader touches.
        static constexpr u32 UBO_WATER_DISTURBANCE = 63;
        // Analytic sphere-proxy AO params + the frame's proxy array (issue
        // #710) — SphereProxyAOUBO, read by compute/SphereProxyAO.comp.
        //
        // The SECOND of the three numbers the note above reserved out of the
        // uniform-buffer namespace, and taken for the same reason 63 was: the
        // SSBO namespace is full, so a uniform block is the only kind of buffer
        // binding left to claim. That is also why the proxy ARRAY rides this
        // block rather than an SSBO of its own — 128 vec4s is 2 KB against the
        // 16 KB GL 4.6 guarantees for a uniform block, so it fits with room to
        // spare and costs no second binding.
        //
        // The within-shader rule holds: 64 is also TEX_DDGI_VISIBILITY (sampler)
        // and SSBO_GPU_STATS (storage), and SphereProxyAO.comp declares neither
        // — it includes neither DDGICommon.glsl nor GPUReadbackStats.glsl, and
        // must not start to.
        static constexpr u32 UBO_SPHERE_PROXY_AO = 64;
        // Hardware ray tracing (issue #978) — RayTracingProbeParams, read by
        // compute/RayTracingProbe.comp.
        //
        // THE LAST FREE BUFFER BINDING IN THE ENGINE. 63/64/65 were the three
        // numbers the note above reserved out of the uniform-buffer namespace;
        // 63 went to #967 and 64 to #710, so this is the third and final one.
        // The SSBO namespace has been full since SSBO_GPU_STATS. After this
        // line, a feature that wants a buffer binding must ride an existing
        // block or renumber a family — say so in the issue before starting.
        //
        // #978 needs exactly ONE, and that is the point of the design rather
        // than luck: the TLAS, the ray batch, the hit batch and the three GPU
        // Scene tables all reach the shader as DEVICE ADDRESSES carried inside
        // this block (GL_EXT_buffer_reference), so a subsystem that would
        // naively have wanted five bindings costs one. The acceleration
        // structure itself needs no descriptor at all —
        // accelerationStructureEXT(uvec2) converts an address directly.
        //
        // The within-shader rule holds: 65 is also TEX_VSM_PHYSICAL (sampler),
        // and RayTracingProbe.comp declares no VSM sampler and must not start
        // to.
        static constexpr u32 UBO_RAY_TRACING = 65;
        static constexpr u32 UBO_SNOW_COMPUTE = 66;         // Snow accumulate/deform clipmap params (SnowComputeUBO)
        static constexpr u32 UBO_TERRAIN_EROSION = 67;      // Hydraulic-erosion droplet params (TerrainErosionUBO)
        static constexpr u32 UBO_LIGHT_CULLING = 68;        // Forward+/clustered light-cull dispatch params (LightCullingUBO) — the CULLER's view/counts; UBO_FORWARD_PLUS (25) is the shading side
        static constexpr u32 UBO_VIRTUAL_CLUSTER_CULL = 69; // Virtual-geometry cluster cull params (VirtualClusterCullUBO) — refilled per instance dispatch
        static constexpr u32 UBO_VIRTUAL_RASTER = 70;       // Virtual-geometry SW raster + debug colorize params (VirtualRasterUBO)
        static constexpr u32 UBO_INSTANCE_CULL = 71;        // GPU instance frustum/occlusion cull params (InstanceCullUBO)
        // The completion of the same sweep — the six compute shaders
        // whose passes never ran in the live log but carried the
        // identical bare-uniform debt (issue #691).
        static constexpr u32 UBO_OCEAN_FFT = 73;             // Ocean FFT chain params (OceanFFTUBO) — one block shared by SpectrumEvolve/FFTButterfly/Assemble, refilled per dispatch
        static constexpr u32 UBO_CLOUD_NOISE_GEN = 74;       // Cloud-noise volume bake params (CloudNoiseGenUBO) — startup bake, two dispatches
        static constexpr u32 UBO_CLOUD_SHADOW_GEN = 75;      // Cloud shadow-map generation params (CloudShadowGenUBO) — the generator side; consumers read UBO_ATMOSPHERE_SHADING (54)
        static constexpr u32 UBO_PRECIPITATION_FEED = 76;    // Precipitation→snow feed params (PrecipitationFeedUBO) — NOT UBO_PRECIPITATION (18), the render-side block
        static constexpr u32 UBO_REFLECTION_PROBE_CULL = 77; // Reflection-probe cluster-cull params (ReflectionProbeCullUBO) — the seventh bare-uniform file, found live

        // (The GL 4.6 GL_MAX_UNIFORM_BUFFER_BINDINGS minimum guarantee of 84 is
        // asserted once, against UBO_BINDING_LIMIT, below — naming a single
        // hand-picked constant here is what let the range drift unnoticed.)
        // The heap-offset table (issue #691). std140 uvec4[] of
        // RHI::HeapOffset values, indexed by the SAME TEX_* constant a slot-based
        // shader would have used in `layout(binding = N)`. That reuse is the
        // point: it is ADR 0011 §1.1's "the number survives, promoted from a
        // compile-time constant to runtime data", and it makes the bindless and
        // slot-based variants of one shader structurally unable to disagree
        // about which texture is which. Written by
        // RGCommandContext::BindTextureOrHeapOffset, read via
        // include/BindlessHeap.glsl's OLO_HEAP_* macros.
        static constexpr u32 UBO_HEAP_OFFSETS = 56;
        // GPU-pushable shader debug draws (issue #725): the render-side params
        // for DebugDrawPrimitives.glsl — main-camera view-projection, the
        // observer-camera inverse view-projection that gives meaning to the
        // ObserverCameraNDC coordinate space, viewport size + line width (the
        // expansion is a screen-space quad, so it needs pixels), and the
        // primitive selector that picks which channel this draw expands.
        // Push-side shaders never see this block — they only touch the SSBOs.
        static constexpr u32 UBO_DEBUG_DRAW = 57;
        // Distance-impostor reflection probe set (issue #705): per-frame probe
        // array (positions, radii, blend, intensity, dMax, layer) + the
        // cluster-lookup params for the per-cluster probe mask. Uploaded by
        // ReflectionProbeArray, read by the deferred/forward lit passes and
        // the ReflectionProbeCull compute.
        static constexpr u32 UBO_REFLECTION_PROBES = 58;
        // Colour-vision deficiency adaptation params (issue #458): mode,
        // severity, correct-vs-simulate, display gamma. Read by
        // PostProcess_ColorBlind.glsl; the C++ twin is
        // OloEngine/Accessibility/AccessibilitySettings.h's ColorBlindUBOData.
        // Deliberately NOT folded into UBO_USER_0 (PostProcessUBOData): that
        // block is full, and growing it would change the std140 layout every
        // PostProcess_*.glsl declares.
        // 78, NOT 73: issue #691 claimed 73 for UBO_OCEAN_FFT while this
        // branch was open. Two UBOs sharing a binding point is silent data
        // corruption, not a build error, so this moved on merge — and the GLSL
        // block in PostProcess_ColorBlind.glsl plus ColorBlindMath's binding
        // assertion move with it.
        static constexpr u32 UBO_COLORBLIND = 78;

        // GPU prefix-sum / parallel-scan dispatch params (issue #713).
        // PrefixSumUBO — Count + the two "what does this level emit" flags,
        // refilled per dispatch by GPUPrefixSum's recursion over block totals.
        static constexpr u32 UBO_PREFIX_SUM = 79;

        // GPU terrain LOD quadtree descent params (TerrainCullUBO — issue #714):
        // the six terrain-LOCAL frustum planes, the camera position, the
        // precomputed projection scale and the tree/buffer dimensions. Shared
        // verbatim by all four Terrain*.comp kernels through
        // include/TerrainCullParams.glsl. NOT folded into UBO_TERRAIN (10) —
        // that block is the RENDER side, declared by five terrain .glsl files
        // across three stages each, and growing it would relayout every one of
        // them for data no drawing stage reads.
        //
        // 80, not 79: #714 and #713 were developed in parallel and both claimed
        // 79. #713 landed first (as #819), so it keeps the number — two UBOs on
        // one binding is silent data corruption, not a build error.
        static constexpr u32 UBO_TERRAIN_CULL = 80;

        // Virtual Shadow Maps (issue #702). GLSL twins:
        // include/VirtualShadowResources.glsl's VirtualShadowGlobals and
        // VirtualShadowPass blocks.
        //
        // The globals block is read by the nine VSM compute kernels, by the depth
        // raster AND by every lit shader that samples the map — one upload, one
        // set of clip projections, so a producer and a consumer cannot disagree
        // about which clip level covers a world position (the archetypal VSM bug:
        // mark level L, sample level L+1, read an unallocated page, render
        // unshadowed). The pass block is per-dispatch/per-draw scratch, refilled
        // immediately before each use per the #691 pattern.
        //
        // 81/82, third numbering in one PR: #713 took 79 and #714 took 80 while
        // this branch was in flight, and the LATER arrival is the one that moves
        // — a shipped binding cannot be renumbered without touching every shader
        // that already names it. One UBO slot now remains below the GL 4.6
        // minimum guarantee of 84; the static_assert below is the tripwire.
        static constexpr u32 UBO_VIRTUAL_SHADOW = 81;
        static constexpr u32 UBO_VIRTUAL_SHADOW_DRAW = 82;

        // The LAST uniform-buffer index below MIN_GUARANTEED_BUFFER_BINDINGS
        // (84), taken by the GPU terrain authoring brushes (issue #716). Both
        // brush kernels — compute/Terrain_SculptBrush.comp and
        // compute/Terrain_PaintBrush.comp — share this ONE block rather than
        // taking a slot each, because after this there are none left: an
        // addition past here has to either reclaim a retired binding or move the
        // block to an SSBO, and the static_assert against
        // MIN_GUARANTEED_BUFFER_BINDINGS below is what turns that into a compile
        // error instead of a silently unbound block on a conforming driver.
        // Refilled immediately before each dispatch, per the issue #691 pattern.
        static constexpr u32 UBO_TERRAIN_BRUSH = 83;

        // ONE past the highest engine UBO binding above. Every consumer that
        // needs to size an array over "all UBO bindings" derives it from here
        // instead of naming a hand-picked constant — GLStateGuard's UBO-leak
        // snapshot and VulkanBindingState's bind-point mirror both did, and
        // both silently stopped covering the top of the range when this file
        // grew (GLStateGuard's own comment records it drifting twice before
        // that). A hand-picked name has to be MOVED on every addition; this
        // one only has to be RAISED when a binding exceeds it, which the
        // static_assert below makes a compile error rather than a black frame.
        static constexpr u32 UBO_BINDING_LIMIT = 84;
        static_assert(UBO_WATER_DISTURBANCE < UBO_BINDING_LIMIT &&
                          UBO_AUTO_EXPOSURE < UBO_BINDING_LIMIT && UBO_INSTANCE_CULL < UBO_BINDING_LIMIT &&
                          UBO_REFLECTION_PROBE_CULL < UBO_BINDING_LIMIT &&
                          UBO_REFLECTION_PROBES < UBO_BINDING_LIMIT && UBO_HEAP_OFFSETS < UBO_BINDING_LIMIT &&
                          UBO_DEBUG_DRAW < UBO_BINDING_LIMIT && UBO_PRECIPITATION_FEED < UBO_BINDING_LIMIT &&
                          UBO_COLORBLIND < UBO_BINDING_LIMIT && UBO_PREFIX_SUM < UBO_BINDING_LIMIT &&
                          UBO_TERRAIN_CULL < UBO_BINDING_LIMIT &&
                          UBO_VIRTUAL_SHADOW < UBO_BINDING_LIMIT &&
                          UBO_VIRTUAL_SHADOW_DRAW < UBO_BINDING_LIMIT &&
                          UBO_TERRAIN_BRUSH < UBO_BINDING_LIMIT &&
                          UBO_SPHERE_PROXY_AO < UBO_BINDING_LIMIT,
                      "UBO_BINDING_LIMIT must stay one past the highest engine UBO binding");
        // GL 4.6's MINIMUM guarantee for GL_MAX_UNIFORM_BUFFER_BINDINGS — the floor every
        // conforming implementation must meet. It is a COUNT, so it is an EXCLUSIVE upper bound:
        // the portable binding indices are 0..83, and 84 itself must never be handed out. Compare
        // against it with `<` (an array sized by it, like the bind-state mirror's, makes that
        // automatic); `<=` is only correct for a value that is itself a count, which is why the
        // UBO_BINDING_LIMIT assert above uses one. Backend-neutral on purpose: it is a GL-derived
        // bound that the Vulkan bind-state mirror also sizes its arrays to
        // (VulkanBindingState::kMaxBufferBindings aliases this), and it used to be spelled as a
        // bare 84 in both places. Naming it here rather than there is what lets a GL-only test
        // assert against it — VirtualShadowMapLocalTest reached into
        // Platform/Vulkan/VulkanBindingState.h for the constant and stopped compiling under
        // OLO_WITH_VULKAN=OFF, which nothing built until #811 added the CI job.
        static constexpr u32 MIN_GUARANTEED_BUFFER_BINDINGS = 84;
        static_assert(UBO_BINDING_LIMIT <= MIN_GUARANTEED_BUFFER_BINDINGS,
                      "Engine UBO binding points exceed the GL 4.6 minimum GL_MAX_UNIFORM_BUFFER_BINDINGS");

        // The uniform binding points that host MORE THAN ONE block layout across
        // the shader sources (ADR 0025 §5a). On these a buffer must declare the
        // GLSL block it holds (UniformBuffer::Create's block name), because an
        // occupant of another layout is a valid buffer of a plausible size: the
        // vegetation deformer read the skeletal deformer's block at 65 as its
        // own (#1437). Everywhere else one layout owns the point and the byte
        // range is the whole check.
        //
        // Not hand-maintained in spirit: UniformBlockContractSourceTest derives
        // the set from OloEditor/assets/shaders and fails when this disagrees.
        [[nodiscard]] static constexpr bool IsMultiLayoutUBOBinding(u32 binding) noexcept
        {
            switch (binding)
            {
                case UBO_CAMERA:            // CameraMatrices / Camera (one layout, two spellings)
                case UBO_MATERIAL:          // PBR material, particle params
                case UBO_USER_0:            // post-process, IBL, DDGI, groom, splat, VSM family...
                case UBO_USER_1:            // motion blur, splat sort
                case UBO_SSS:               // snow SSS blur, skin diffusion
                case UBO_PRECIPITATION:     // precipitation, shadow probes, material lab
                case UBO_DEFERRED_LIGHTING: // deferred controls, spike parameters
                case UBO_INSTANCE_CULL:     // ordinary instances and animated crowd tiers
                case UBO_RAY_TRACING:       // every ray-tracing and deform producer
                    return true;
                default:
                    return false;
            }
        }

        // The multi-layout binding points with NO frame owner: nothing
        // publishes a buffer there for the frame, so every reader binds its
        // own before it reads
        // (docs/agent-rules/shared-uniform-binding-bind-before-dispatch.md) and
        // none may depend on what the previous pass left. The other two are
        // frame-published: the frame's camera (0) and the dispatcher's
        // material block (2) are there for every pass to read, and a tenant
        // that displaces the camera puts it back (the bakes do, issue #1687).
        // The motion-blur matrices at 8 were frame-published until #1687 and
        // are pass-scoped now: Renderer3D::BindMotionMatrices.
        //
        // FramePredecessorPoison leaves another layout on exactly these after
        // every render-graph pass and requires an unchanged frame.
        [[nodiscard]] static constexpr bool IsPassScopedUBOBinding(u32 binding) noexcept
        {
            return IsMultiLayoutUBOBinding(binding) && binding != UBO_CAMERA && binding != UBO_MATERIAL;
        }

        // =============================================================================
        // TEXTURE SAMPLER BINDINGS
        // =============================================================================

        static constexpr u32 TEX_DIFFUSE = 0;     // Primary diffuse/albedo texture
        static constexpr u32 TEX_SPECULAR = 1;    // Specular/metallic texture
        static constexpr u32 TEX_NORMAL = 2;      // Normal map
        static constexpr u32 TEX_HEIGHT = 3;      // Height/displacement map
        static constexpr u32 TEX_AMBIENT = 4;     // Ambient occlusion
        static constexpr u32 TEX_EMISSIVE = 5;    // Emissive map
        static constexpr u32 TEX_ROUGHNESS = 6;   // Roughness map
        static constexpr u32 TEX_METALLIC = 7;    // Metallic map
        static constexpr u32 TEX_SHADOW = 8;      // Shadow map (CSM, sampler2DArrayShadow)
        static constexpr u32 TEX_ENVIRONMENT = 9; // Environment/skybox
        static constexpr u32 TEX_USER_0 = 10;     // User-defined texture 0
        static constexpr u32 TEX_USER_1 = 11;     // User-defined texture 1
        static constexpr u32 TEX_USER_2 = 12;     // User-defined texture 2
        // The budgeted local-light shadow atlas (issue #435) — a 1-layer depth
        // array holding every spot / point-face shadow tile. Replaces the old
        // 4-layer spot array on this slot; of the four point-cubemap slots
        // 14-17 it also freed, 14/15 now carry the reflection-probe cubemap
        // arrays (issue #705), 16 the scene lightmap atlas (issue #439), and
        // 17 the shared blue-noise tile (issue #706, declared below).
        static constexpr u32 TEX_SHADOW_ATLAS = 13; // Local-light shadow atlas (sampler2DArrayShadow, 1 layer)
        // Distance-impostor reflection probes (issue #705): every baked
        // probe's prefiltered radiance chain and R32F radial-distance field,
        // one array layer per probe (samplerCubeArray). Published by
        // ReflectionProbeArray::BindForShading; consumed by the deferred and
        // forward lit passes via include/ReflectionProbes.glsl.
        static constexpr u32 TEX_REFLECTION_PROBE_RADIANCE = 14; // RGBA32F prefilter chains (roughness mips)
        static constexpr u32 TEX_REFLECTION_PROBE_DISTANCE = 15; // R32F radial distance + max-mips
        // Scene lightmap atlas (issue #439): baked indirect irradiance E in the
        // reference tracer's physical units (the DDGI atlas convention), one
        // RGBA16F texture for the whole scene. Per-instance atlas regions ride
        // InstanceData::LightmapScaleOffset; the parameters block is UBO_LIGHTMAP.
        // Bound through the heap-bindless seam (PBR_MultiLight is a converted
        // program), consumed via include/LightmapSampling.glsl.
        static constexpr u32 TEX_LIGHTMAP = 16; // Scene lightmap atlas (sampler2DArray, RGBA16F, one layer per page — issue #868)
        // The shared screen-space blue-noise tile (issue #706): 64x64 RG8, two
        // channels of independent void-and-cluster noise generated on the CPU by
        // Renderer/BlueNoise.h and sampled through
        // include/StochasticCommon.glsl. Nearest-filtered, repeat-wrapped; the
        // shader wraps with a bitmask, so the sampler wrap mode is belt-and-braces.
        //
        // Took slot 17 — free in the SAMPLER namespace since issue #435 retired
        // the point-cubemap slots — deliberately, so this costs no renumbering of
        // TEX_SHADER_GRAPH_0 and therefore does not move MAX_ENGINE_TEXTURE_SLOTS
        // or HEAP_IMAGE_SLOT_BASE. That derived-base drift is what issue #702
        // caused and BindlessShaderPipeline.HeapImageBaseMatchesTheBindingLayout
        // now guards; not triggering it at all beats triggering it correctly.
        //
        // 17 IS claimed in the other two namespaces (UBO_FOG,
        // SSBO_INSTANCE_DRAW_INDIRECT). Legal on GL's disjoint namespaces and on
        // Vulkan too, EXCEPT within one shader — the ADR item A2 collision that
        // moved TEX_DDGI_VISIBILITY off 57. So the standing constraint is: no
        // shader may sample this slot AND declare uniform/storage block 17.
        // Checked by StochasticSamplerTest.NoShaderCollidesWithTheBlueNoiseSlot,
        // which parses the shader tree rather than trusting this comment.
        static constexpr u32 TEX_BLUE_NOISE = 17;           // Shared blue-noise tile (sampler2D, RG8, 64x64)
        static constexpr u32 TEX_POSTPROCESS_LUT = 18;      // Post-process color grading LUT
        static constexpr u32 TEX_POSTPROCESS_DEPTH = 19;    // Post-process scene depth access
        static constexpr u32 TEX_SSAO = 20;                 // Blurred SSAO result
        static constexpr u32 TEX_SSAO_NOISE = 21;           // SSAO 4x4 rotation noise texture
        static constexpr u32 TEX_SCENE_NORMALS = 22;        // View-space normals from G-buffer
        static constexpr u32 TEX_TERRAIN_HEIGHTMAP = 23;    // Terrain heightmap (R32F)
        static constexpr u32 TEX_TERRAIN_SPLATMAP = 24;     // Terrain splatmap 0 (RGBA8, layers 0-3)
        static constexpr u32 TEX_TERRAIN_ALBEDO_ARRAY = 25; // Terrain albedo layer array (Texture2DArray)
        static constexpr u32 TEX_TERRAIN_NORMAL_ARRAY = 26; // Terrain normal map layer array (Texture2DArray)
        static constexpr u32 TEX_TERRAIN_ARM_ARRAY = 27;    // Terrain ARM layer array (Texture2DArray)
        static constexpr u32 TEX_TERRAIN_SPLATMAP_1 = 28;   // Terrain splatmap 1 (RGBA8, layers 4-7)
        static constexpr u32 TEX_WIND_FIELD = 29;           // 3D wind velocity field (sampler3D, RGBA16F)
        static constexpr u32 TEX_SNOW_DEPTH = 30;           // Snow accumulation depth map (sampler2D, R32F)
        static constexpr u32 TEX_PRECIPITATION_NOISE = 31;  // Precipitation streak/lens noise (sampler2D)
        // Nearest water-surface depth (DEPTH_COMPONENT32F) captured by WaterRenderPass;
        // sampled by the underwater-fog stage in the ToneMap pass to find the per-pixel
        // wavy water boundary (water-ocean.md §7.2). Took GTAO-reserved
        // slot 32 — GTAO binds low sequential slots (0-5) instead, so 33-35 stay free.
        static constexpr u32 TEX_UNDERWATER_WATER_DEPTH = 32;
        // Comparison-OFF raw-depth views of the CSM array / shadow atlas, bound as
        // plain sampler2DArray so the PCSS blocker search can read raw occluder
        // depth (the hardware sampler2DArrayShadow at TEX_SHADOW / TEX_SHADOW_ATLAS
        // only yields the comparison result). Took the formerly GTAO-reserved
        // slots 33-34 (GTAO binds low sequential slots 0-5 instead).
        static constexpr u32 TEX_SHADOW_CSM_RAW = 33;   // Raw-depth view of the CSM array (PCSS blocker search)
        static constexpr u32 TEX_SHADOW_ATLAS_RAW = 34; // Raw-depth view of the shadow atlas (PCSS blocker search)
        static constexpr u32 TEX_SSR_HZB = 35;          // Min-depth HZB pyramid for HiZ-accelerated SSR traversal (#284)
        static constexpr u32 TEX_WATER_NORMAL_0 = 36;   // Water scrolling normal map 0
        static constexpr u32 TEX_WATER_NORMAL_1 = 37;   // Water scrolling normal map 1
        static constexpr u32 TEX_WATER_NOISE = 38;      // Water specular noise texture
        static constexpr u32 TEX_WATER_DEPTH = 39;      // Scene depth for water depth effects
        static constexpr u32 TEX_WATER_REFRACTION = 40; // Pre-water scene color for refraction
        static constexpr u32 TEX_WATER_FOAM = 41;       // Foam texture
        static constexpr u32 TEX_WATER_SSR = 42;        // SSR reflection result for water
        // Deferred renderer G-Buffer sampler slots (consumed by DeferredLightingPass).
        // RT0: Albedo (RGB) + Metallic (A) — RGBA8
        // RT1: Octahedral Normal (RG) + Roughness + AO — RGBA16F (packed)
        // RT2: Emissive (RGB) + Material flags (A) — RGBA16F
        // RT3: Velocity (RG) — RG16F
        // RT5: Baked lightmap irradiance (RGB) + coverage (A) — RGBA16F (issue #865)
        static constexpr u32 TEX_GBUFFER_ALBEDO = 43;   // G-Buffer RT0 (albedo + metallic)
        static constexpr u32 TEX_GBUFFER_NORMAL = 44;   // G-Buffer RT1 (normal + roughness + AO)
        static constexpr u32 TEX_GBUFFER_EMISSIVE = 45; // G-Buffer RT2 (emissive + flags)
        static constexpr u32 TEX_GBUFFER_VELOCITY = 46; // G-Buffer RT3 (velocity)
        static constexpr u32 TEX_GBUFFER_DEPTH = 47;    // G-Buffer depth attachment
        // Weighted-blended OIT accumulation targets. Sampled by
        // OIT_Resolve.glsl; written to (not sampled) by transparent passes
        // when RendererSettings::OITEnabled is on (path-agnostic).
        static constexpr u32 TEX_OIT_ACCUM = 48;     // OIT accum buffer (RGBA32F: sum(Ci*ai*wi), sum(ai*wi))
        static constexpr u32 TEX_OIT_REVEALAGE = 49; // OIT revealage buffer (R16F: prod(1 - ai))
        // FFT ocean cascade textures (water-ocean.md §1). Sampled by
        // Water.glsl when the surface is in FFT mode (rgb = choppy displacement,
        // a = foam; and rgb = normal, a = Jacobian respectively).
        static constexpr u32 TEX_WATER_FFT_DISPLACEMENT = 50; // dx, height, dz, foam
        static constexpr u32 TEX_WATER_FFT_DERIVATIVES = 51;  // normal.xyz, jacobian
        // Planar-reflection color target (the opaque scene re-rendered from the
        // mirrored camera) sampled projectively by Water.glsl. Sits right after
        // the FFT cascade slots so all water inputs stay contiguous; the
        // shader-graph user base shifts up by one to keep "after engine slots".
        static constexpr u32 TEX_WATER_PLANAR_REFLECTION = 52;
        // Integrated froxel fog volume (sampler3D, RGBA16F: rgb = accumulated
        // in-scatter, a = transmittance) written by the VolumetricFogPass
        // compute chain and sampled by PostProcess_Fog.glsl (issue #435). The
        // shader-graph user base shifts up by one, per the established
        // procedure for new engine slots.
        static constexpr u32 TEX_FROXEL_FOG = 53;
        // Screen-space fluid intermediates (issue #630): the bilateral-smoothed
        // view-space depth and the additive thickness/foam accumulation target,
        // written by the fluid depth/smooth/thickness passes and sampled by the
        // fluid composite. The shader-graph user base shifts up by two, per the
        // established procedure for new engine slots.
        static constexpr u32 TEX_FLUID_DEPTH = 54;     // R32F view-space depth (smoothed)
        static constexpr u32 TEX_FLUID_THICKNESS = 55; // RG16F: r = thickness, g = speed-weighted thickness (foam)
        // Realtime DDGI probe atlases (issue #632), written by the DDGI update
        // passes and sampled by the deferred/forward lit passes via
        // include/DDGICommon.glsl (and exposed as the shared binding a future
        // froxel-fog bounce term can sample).
        static constexpr u32 TEX_DDGI_IRRADIANCE = 56; // RGBA16F octahedral irradiance atlas (6x6 interior + 1px border per probe)
        // TEX_DDGI_VISIBILITY was 57 and is now 64 (issue #691,
        // ADR item A2): 57 was triple-booked across GL's disjoint namespaces
        // (UBO_DEBUG_DRAW = 57 + this sampler + the SSBO_VERTEX_PULL stream
        // below), and DDGI_Capture.glsl is the first shader that PULLS its
        // vertices (SSBO 57) while also including DDGICommon.glsl (sampler 57)
        // — on Vulkan's single-set model that is a real within-shader
        // collision, unlike the UBO (DebugDrawPrimitives never pulls).
        // 64 was outside every namespace's used range; the shader-graph user
        // base below shifts up past it, per the established procedure for new
        // engine slots. Mirrors include/DDGICommon.glsl's global-sampler block.
        static constexpr u32 TEX_DDGI_VISIBILITY = 64; // RG16F Chebyshev atlas (mean, mean^2 distance; 14x14 interior + 1px border)
        static constexpr u32 TEX_DDGI_PROBE_DATA = 58; // RGBA16F per-probe data (xyz = relocation offset / spacing, w = state)
        // Volumetric cloudscape inputs (issue #633): tiling Perlin-Worley 3D
        // noise (base 128³ + detail 32³, RGBA8, repeat), the 2D weather map
        // (R = coverage, G = type, B = wetness), and the top-down cloud-shadow
        // transmittance map sampled by the PBR direct-light path. Together with
        // the DDGI atlases above, the shader-graph user base shifts up by
        // seven, per the established procedure for new engine slots.
        static constexpr u32 TEX_CLOUD_BASE_NOISE = 59;   // sampler3D RGBA8 (repeat)
        static constexpr u32 TEX_CLOUD_DETAIL_NOISE = 60; // sampler3D RGBA8 (repeat)
        static constexpr u32 TEX_CLOUD_WEATHER_MAP = 61;  // sampler2D RGBA8
        static constexpr u32 TEX_CLOUD_SHADOW = 62;       // sampler2D R8 (1 = unshadowed transmittance)
        // Shade between mountains (issue #2173, Renderer/MountainShadeMap.h): RG16F, how
        // high it reaches over each place. SHARES THE NUMBER of TEX_FLUID_THICKNESS: the
        // last free number would leave a shader graph one texture. No shader declares
        // both, and every pass that lights a surface binds it itself (mesh dispatch,
        // deferred lighting, froxel scatter), so what the fluid composite leaves on the
        // slot is never read. No lit shader has a buffer at 55 (UBO_IMPOSTOR_BAKE and
        // SSBO_PREFIX_SUM_BLOCK_SUMS belong to bakes and compute).
        static constexpr u32 TEX_MOUNTAIN_SHADE = 55;
        // 63 is deliberately left unused in the SAMPLER namespace: it is
        // SSBO_BONE_PULL in the storage namespace (see below), and keeping the
        // number sampler-free means no shader can ever recreate the A2
        // collision on Vulkan's single-set model. The shader-graph base sits
        // past TEX_DDGI_VISIBILITY (64), per the established shift procedure.
        //
        // The Virtual Shadow Map physical page pool (issue #702). 65, NOT 57 — 57
        // is free in the sampler namespace today, but it is also SSBO_VERTEX_PULL,
        // and include/VirtualShadowSampling.glsl is included by shaders that DO
        // pull their vertices (the deferred-lighting fullscreen pass among them),
        // which is exactly the within-shader collision the A2 renumber above
        // exists to prevent.
        static constexpr u32 TEX_VSM_PHYSICAL = 65; // usampler2D R32UI — raw float depth bits, point-sampled
        // The shared volumetric shadow volume (issue #723): a light-space
        // sampler3D R32F holding the optical depth accumulated FROM the light
        // through the participating media, as two stacked cascades — cloud
        // layer (slices [0, kSlices)) and fog (slices [kSlices, 2*kSlices)).
        // Written by compute/VolumetricShadow_Generate.comp, read by the cloud
        // raymarch and the froxel fog scatter through
        // include/VolumetricShadowCommon.glsl. GLSL twin: u_VolumetricShadowVolume.
        static constexpr u32 TEX_VOLUMETRIC_SHADOW = 66; // sampler3D R32F — optical depth from the light (2 stacked cascades)
        // Moved 65 -> 66 for TEX_VSM_PHYSICAL, then 66 -> 67 for
        // TEX_VOLUMETRIC_SHADOW, per the established shift procedure.
        // Terrain adaptive virtual texturing (issue #715). GLSL twin:
        // include/TerrainVirtualTexture.glsl, which is the ONLY place either is
        // declared.
        //
        // The cache is a two-LAYER array rather than two 2D textures, and that
        // is a slot-budget decision made deliberately: every texture slot added
        // here shifts HEAP_IMAGE_SLOT_BASE, and that base is mirrored by a
        // hand-written literal in BindlessHeap.glsl (see the storage-image
        // section below for the #702 incident). One array costs one slot and one
        // layered image binding instead of two of each.
        //   layer 0 = albedo.rgb + AO, layer 1 = normal.xy + roughness + metallic
        static constexpr u32 TEX_TERRAIN_VT_INDIRECTION = 67; // RGBA8 + mip chain: virtual page -> physical tile
        static constexpr u32 TEX_TERRAIN_VT_CACHE = 68;       // RGBA8 2-layer physical cache atlas

        // Deferred baked-GI G-Buffer target (issue #865): the sixth G-Buffer
        // attachment, holding the baked lightmap irradiance E sampled during the
        // G-Buffer pass plus its coverage in .a. Numbered here rather than next to
        // TEX_GBUFFER_DEPTH because 48..68 are all taken; the G-Buffer slots are a
        // semantic group, not a contiguous range. The shader-graph user base below
        // shifts up by one, per the established procedure for new engine slots —
        // which also moves HEAP_IMAGE_SLOT_BASE, so
        // include/BindlessHeap.glsl's OLO_HEAP_IMAGE_BASE literal (and
        // BindlessHeapGpuTest.cpp's inline copy) move with it.
        static constexpr u32 TEX_GBUFFER_BAKEDGI = 69; // G-Buffer RT5 (baked lightmap irradiance + coverage)

        // Boat / actor wake foam (issue #967). RG16F; only .r is read, .g is
        // reserved. World-anchored and toroidally stored — see
        // Renderer/Water/WaterDisturbanceField.h for the addressing, and note
        // that this is the SAMPLED view; the compute writes the same texture
        // through storage image unit 0.
        static constexpr u32 TEX_WATER_DISTURBANCE = 70;

        // Seabed depth field for shore wave deformation (issue #1033). RGBA16F:
        // r = water depth in metres, gb = d(depth)/d(worldXZ), a reserved.
        // Baked by WaterShoreDepthSystem from the scene's terrain and sampled
        // per-vertex by the water displacement chain; the encoding contract is
        // Renderer/Water/WaterShoreDepth.h. The shader-graph user base shifts up
        // by one, per the established procedure for new engine slots.
        static constexpr u32 TEX_WATER_SHORE_DEPTH = 71;

        // Ray-traced shadow visibility mask (issue #1056). RGBA16F, screen
        // resolution: ONE CHANNEL PER LIGHT, up to kRayTracedShadowMaskChannels
        // (4). 1 = fully lit, 0 = fully occluded; a channel no light was
        // assigned is 1 so a stale sample can only ever brighten, never darken.
        // Which light reads which channel travels in ShadowUBO's
        // RayTracedShadowLightIndices, and the encoding contract is
        // Renderer/Shadow/ShadowTechnique.h. Sampled by the deferred lighting
        // shaders; produced by RayTracedShadowPass. The shader-graph user base
        // shifts up by one, per the established procedure for new engine slots.
        static constexpr u32 TEX_RAY_TRACED_SHADOW = 72;

        // ReSTIR DI's resolved direct-lighting radiance (issue #1140). The
        // deferred lighting shader samples it INSTEAD of running its own
        // punctual / area light loop when the tier is live; alpha 0 means the
        // tier produced no value at this pixel, which is the distinction a
        // black texel alone cannot carry.
        static constexpr u32 TEX_RESTIR_DI_RADIANCE = 73;

        // ReSTIR GI's resolved one-bounce INDIRECT DIFFUSE (issue #1169). The
        // deferred lighting shader uses it INSTEAD of the ambient ladder's
        // diffuse rung when the tier is live; alpha 0 means the tier produced no
        // value at this pixel, which is the distinction a black texel alone
        // cannot carry.
        //
        // ADDING THIS SLOT MOVED HEAP_IMAGE_SLOT_BASE 75 -> 76, which is a SHADER
        // EDIT: OLO_HEAP_IMAGE_BASE in include/BindlessHeap.glsl and the copy in
        // BindlessHeapGpuTest.cpp's inline prologue moved with it in the same
        // commit. See the derived-base warning below - every engine texture slot
        // ever added has moved that base and none has moved the offset table's
        // size, so the table size is a coincidence rather than a check.
        static constexpr u32 TEX_RESTIR_GI_RADIANCE = 74;

        // The GROOM COAT-SHADOW VOLUME (issue #1248) — a sampler3D RGBA32F in
        // GROOM OBJECT SPACE holding, per voxel, the coat's mean fibre direction
        // times its coherence (xyz) and its fibre areal density in 1/metre (w).
        // Marched by GroomStrand.glsl through include/GroomCoatShadowCommon.glsl
        // to get the expected fibre crossings between a strand and a light.
        // CPU twin: OloEngine/Groom/GroomCoatShadow.h.
        //
        // ONE RGBA texture rather than a separate density and direction pair,
        // and that is a bandwidth decision rather than a packing convenience.
        // The march is a per-fragment hot loop — about ten taps per light — so
        // two fetches per step would double its bandwidth for a channel the
        // isotropic arm does not read at all. It also costs ONE sampler index,
        // and after this one exactly one remains below the GL 4.6 minimum of 80.
        //
        // SLOT 75 WAS THE LAST UNCLAIMED INDEX. 57 and 63 are deliberately kept
        // sampler-free for the Vulkan vertex-pull and bone-pull SSBO streams and
        // are NOT available; see the storage-buffer section.
        //
        // ADDING THIS SLOT MOVED TEX_SHADER_GRAPH_0 77 -> 78 and therefore
        // HEAP_IMAGE_SLOT_BASE 78 -> 79, WHICH IS A SHADER EDIT:
        // OLO_HEAP_IMAGE_BASE in include/BindlessHeap.glsl and the copy in
        // BindlessHeapGpuTest.cpp's inline prologue moved with it in the same
        // commit. This is the SIXTH slot to move that base, and like the first
        // five it did NOT move the offset table's size (86 used entries and 87
        // both round to 88) — so once again the array size, the more obvious of
        // the two mirrors, still matched while the base did not.
        // BindlessShaderPipeline.HeapImageBaseMatchesTheBindingLayout is what
        // actually catches it.
        static constexpr u32 TEX_GROOM_COAT_VOLUME = 75; // sampler3D RGBA32F — xyz = mean fibre direction * coherence, w = areal density

        // The SKIN THICKNESS MAP (issue #1242) — the KHR_materials_volume
        // thickness texture, red channel, a per-pixel modulation of the
        // material's thickness factor. Sampled by the forward PBR shaders and by
        // the PBR G-Buffer writers; see Renderer/SkinTransmission.h for the unit
        // chain.
        //
        // ITS OWN SLOT rather than a channel of the metallic-roughness texture,
        // whose red and alpha channels glTF leaves unused and which would
        // therefore have been free. A separate image is what glTF actually
        // defines, so riding in the MR texture would make the import a lossy
        // repack and the re-export impossible — and the issue's first acceptance
        // criterion is that the thickness source survives a round-trip.
        static constexpr u32 TEX_SKIN_THICKNESS = 76;

        // The BODY inside a groom's coat-shadow volume (issue #1533) — a
        // sampler3D RGBA8 on TEX_GROOM_COAT_VOLUME's grid, in the same groom
        // object space: A the body the coat grows on as box-filtered
        // occupancy, marched by GroomStrand.glsl for the lights no shadow map
        // answers at the strand; RGB the share of the sky it leaves, for the
        // environment term. CPU twin: GroomCoatShadow::DensityVolume::Body.
        //
        // ITS OWN SLOT because the coat volume's texture could not hold it at
        // the skin: trilinear filtering mixes coat and body in a shared cell, so
        // the body rode there as negative density eroded a centimetre clear of
        // every coat voxel, and the dog's ears, legs and tail tip had no core.
        //
        // 77 WAS FREE between the skin thickness map and TEX_SHADER_GRAPH_0, so
        // claiming it moves neither TEX_SHADER_GRAPH_0 nor HEAP_IMAGE_SLOT_BASE:
        // the heap's offset table already had an entry for it. Binding 77 is
        // also UBO_REFLECTION_PROBE_CULL's and SSBO_VSM_STATS's number, in other
        // namespaces and only in compute shaders that never sample this.
        static constexpr u32 TEX_GROOM_COAT_BODY = 77; // sampler3D RGBA8 — a = body occupancy, rgb = the sky it leaves

        // First shader graph user texture slot — must stay after every
        // engine-reserved slot, which is why it MOVES when one is added rather
        // than the new slot being wedged in above it. It has moved four times
        // now; MAX_ENGINE_TEXTURE_SLOTS derives from it so nothing has to be
        // updated alongside.
        //
        // ⚠ MOVING IT MOVES HEAP_IMAGE_SLOT_BASE, WHICH IS MIRRORED IN GLSL BY
        // HAND. #1242's slot was the SIXTH to do this, and the first since #1140
        // to ALSO move the table size (86 used entries round to 88, not the 84
        // they rounded to before) — so both GLSL mirrors moved that time, not
        // just the base literal. #1248's TEX_GROOM_COAT_VOLUME is the SEVENTH and
        // is back in the usual blind spot: 87 used entries still round to 88, so
        // the table size did NOT move and only OLO_HEAP_IMAGE_BASE (78 -> 79)
        // did. See the HEAP_IMAGE_SLOT_BASE comment below.
        static constexpr u32 TEX_SHADER_GRAPH_0 = 78;

        // Tracker capacity for CommandDispatchData::BoundTextureIDs. Must be
        // strictly greater than the highest engine-reserved slot so redundant-
        // bind tracking writes never go out of bounds. Grows with any new
        // TEX_* constant added above.
        static constexpr u32 MAX_ENGINE_TEXTURE_SLOTS = TEX_SHADER_GRAPH_0 + 1;

        // Ensure all engine-reserved texture slots fit within the GL 4.6 minimum guarantee (80 combined units).
        static_assert(TEX_SHADER_GRAPH_0 < 80, "Engine texture slots exceed GL 4.6 minimum GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS");

        // =============================================================================
        // STORAGE-IMAGE (imageLoad / imageStore) BINDINGS — issue #691
        //
        // Image units are a SEPARATE GL namespace from texture units:
        // glBindImageTexture(unit, ...) and glBindTextureUnit(slot, ...) both start
        // at 0 and mean different things. The heap-offset table has only ONE index
        // space, so an image binding at unit 0 and a texture binding at TEX_DIFFUSE
        // would collide and each would silently overwrite the other's offset.
        //
        // Image unit `u` therefore occupies table index HEAP_IMAGE_SLOT_BASE + u.
        // The base is applied on both sides — by RGCommandContext::BindImageOrHeapOffset
        // on the CPU and by include/BindlessHeap.glsl's OLO_HEAP_IMAGE_* macros in
        // the shader — so the shader names the SAME image unit the bind names.
        // That is ADR 0011 amendment (25)'s property preserved across the second
        // descriptor kind.
        //
        // ⚠ THE TWO SIDES CAN DISAGREE, AND HAVE. This comment used to claim they
        // could not "because both derive from this one constant". Only the C++
        // side does: `OLO_HEAP_IMAGE_BASE` in BindlessHeap.glsl is a hand-written
        // literal. And this base is DERIVED — it is MAX_ENGINE_TEXTURE_SLOTS — so
        // it MOVES the moment anyone adds a TEX_* slot above.
        //
        // Issue #702 did exactly that (TEX_VSM_PHYSICAL at 65), shifting the base
        // 66 → 67 while the GLSL literal stayed at 66. Every bindless storage image
        // then resolved one index low and read a SAMPLER descriptor through an
        // image declaration — undefined behaviour, not a blank read.
        //
        // SO: ADDING A TEXTURE SLOT IS ALSO A SHADER EDIT. Update
        // `OLO_HEAP_IMAGE_BASE` in OloEditor/assets/shaders/include/BindlessHeap.glsl
        // (and the copy in BindlessHeapGpuTest.cpp's inline prologue) in the same
        // commit. Both are pinned headlessly by
        // BindlessShaderPipeline.HeapImageBaseMatchesTheBindingLayout, so the drift
        // now fails a test on any machine instead of only a bindless-capable GPU.
        static constexpr u32 HEAP_IMAGE_SLOT_BASE = MAX_ENGINE_TEXTURE_SLOTS;

        // GL 4.6 guarantees GL_MAX_IMAGE_UNITS >= 8. The engine's deepest user is
        // HZBGenerator's 4-mip batch; nothing binds above unit 3.
        static constexpr u32 MAX_ENGINE_IMAGE_SLOTS = 8;

        // Total entries in the shared heap-offset table: every texture slot, then
        // every image slot, rounded UP to a whole uvec4 group (68 + 8 = 76 used
        // entries → 76 declared; the A2 renumber moved the base off a multiple
        // of four). The round-up is why #702's extra texture slot did NOT change
        // this number — 74 and 75 both round to 76 — which is exactly why the
        // image-base drift it caused went unnoticed: the shader's array size, the
        // more obvious of the two mirrors, still matched. #723's TEX_VOLUMETRIC_SHADOW
        // is the third slot to land in that same blind spot (75 → 76 still rounds
        // to 76), so the OLO_HEAP_IMAGE_BASE edit below is again the only visible
        // half of the change. #1056's TEX_RAY_TRACED_SHADOW is the fourth: the
        // base moved 73 → 74 while this table stayed at 84 slots / 21 uvec4s.
        // #1140's TEX_RESTIR_DI_RADIANCE is the FIFTH, and it landed in the same
        // blind spot for the same reason: it pushed TEX_SHADER_GRAPH_0 to 74, so
        // the base moved 74 → 75 and the used count 82 → 83, which still rounds
        // to 84. Five for five — every engine texture slot ever added has moved
        // this base and none has moved the array size, so the array size is not
        // a check, it is a coincidence. What actually catches it is
        // BindlessShaderPipeline.HeapImageBaseMatchesTheBindingLayout, which
        // names both literals and says what breaks; run it after touching any
        // TEX_ constant. The trailing pad entries are never indexed — image units
        // stay < MAX_ENGINE_IMAGE_SLOTS — they only keep the std140 block a
        // whole number of uvec4s. include/BindlessHeap.glsl declares
        // `uvec4 g_OloHeapOffsets[HEAP_OFFSET_TABLE_VEC4S]` and must match.
        static constexpr u32 HEAP_OFFSET_TABLE_SLOTS =
            ((HEAP_IMAGE_SLOT_BASE + MAX_ENGINE_IMAGE_SLOTS + 3u) / 4u) * 4u;
        static constexpr u32 HEAP_OFFSET_TABLE_VEC4S = HEAP_OFFSET_TABLE_SLOTS / 4u;
        static_assert(HEAP_OFFSET_TABLE_VEC4S * 4u == HEAP_OFFSET_TABLE_SLOTS,
                      "The heap-offset table must be a whole number of uvec4s — std140 pads a uint array to a "
                      "16-byte stride, so a partial group would put the last slots outside the block the shader "
                      "declares.");

        // =============================================================================
        // SHADER STORAGE BUFFER OBJECT (SSBO) BINDINGS
        // =============================================================================

        static constexpr u32 SSBO_GPU_PARTICLES = 0; // GPU particle data array
        static constexpr u32 SSBO_ALIVE_INDICES = 1; // Compacted alive particle index buffer
        static constexpr u32 SSBO_COUNTERS = 2;      // Atomic counters (alive/dead/emit counts)
        static constexpr u32 SSBO_FREE_LIST = 3;     // Free-slot indices for emission recycling
        static constexpr u32 SSBO_INDIRECT_DRAW = 4; // Indirect draw command buffer
        static constexpr u32 SSBO_EMIT_STAGING = 5;  // Staging buffer for newly emitted particles
        // 6 was SSBO_FOLIAGE_INSTANCES, "reserved for the GPU-driven foliage
        // path" — a reservation nothing ever claimed: no C++ site referenced
        // the constant and no shader declared a storage block at 6 (foliage
        // instance records ride the bone-pull stream, see SSBO_BONE_PULL).
        // Issue #1015 spent it on SSBO_DDGI_PROBE_AUX (below) when the DDGI
        // and terrain-VT buffers had to move under the Mesa ceiling.
        static constexpr u32 SSBO_SNOW_DEFORMERS = 7; // Snow deformer stamp data (pos, radius, depth)
        static constexpr u32 SSBO_LIGHT_PROBES = 8;   // Light probe SH coefficient data

        // Forward+ light culling SSBOs
        static constexpr u32 SSBO_FPLUS_POINT_LIGHTS = 9;        // Forward+ point light data array
        static constexpr u32 SSBO_FPLUS_SPOT_LIGHTS = 10;        // Forward+ spot light data array
        static constexpr u32 SSBO_FPLUS_LIGHT_INDICES = 11;      // Forward+ per-tile light index list
        static constexpr u32 SSBO_FPLUS_LIGHT_GRID = 12;         // Forward+ per-tile (offset, count) pairs
        static constexpr u32 SSBO_FPLUS_GLOBAL_INDEX = 13;       // Forward+ atomic counter for light index append
        static constexpr u32 SSBO_GPU_PARTICLES_PREV = 14;       // GPU particle previous-frame positions (vec4[maxParticles]) for motion vectors
        static constexpr u32 SSBO_INSTANCE_DATA = 15;            // Per-instance transform/color/entity data indexed by gl_InstanceIndex
        static constexpr u32 SSBO_INSTANCE_CULL_INPUT = 16;      // Full InstanceData[] input to the GPU frustum-cull compute (output goes back to SSBO_INSTANCE_DATA)
        static constexpr u32 SSBO_INSTANCE_DRAW_INDIRECT = 17;   // DrawElementsIndirectCommand populated by the cull compute, read by glDrawElementsIndirect
        static constexpr u32 SSBO_FPLUS_SPHERE_AREA_LIGHTS = 18; // Forward+ sphere area light data array (Karis 2013 representative-point)

        // Automatic exposure / eye adaptation (histogram metering -> ToneMap)
        static constexpr u32 SSBO_AUTO_EXPOSURE_HISTOGRAM = 19; // 256-bin log-luminance histogram (AutoExposureHistogram.comp -> AutoExposureAverage.comp)
        static constexpr u32 SSBO_AUTO_EXPOSURE_STATE = 20;     // [0]=exposure multiplier (<=0 => use manual), [1]=adapted luminance (persists across frames)

        // GPU fluid solver (Position-Based Fluids, issue #630) — Fluid_*.comp
        static constexpr u32 SSBO_FLUID_POSITIONS = 21;      // vec4[max]: xyz world position, w = kill flag (< 0 marked dead)
        static constexpr u32 SSBO_FLUID_VELOCITIES = 22;     // vec4[max]: xyz velocity
        static constexpr u32 SSBO_FLUID_PREDICTED_A = 23;    // vec4[max]: predicted positions, Jacobi ping
        static constexpr u32 SSBO_FLUID_PREDICTED_B = 24;    // vec4[max]: predicted positions, Jacobi pong
        static constexpr u32 SSBO_FLUID_AUX = 25;            // vec4[max]: xyz vorticity omega, w lambda
        static constexpr u32 SSBO_FLUID_GRID_HEAD = 26;      // u32[cells]: neighbour-grid linked-list heads (index+1, 0 = empty)
        static constexpr u32 SSBO_FLUID_GRID_NEXT = 27;      // u32[max]: neighbour-grid linked-list next pointers (index+1)
        static constexpr u32 SSBO_FLUID_COUNTERS = 28;       // GPUFluidCounters (count/emit/kill/scratch)
        static constexpr u32 SSBO_FLUID_EMIT_STAGING = 29;   // GPUFluidEmitEntry[batch]: CPU-staged emissions
        static constexpr u32 SSBO_FLUID_BODY_PROXIES = 30;   // FluidBodyProxy[kFluidMaxBodyProxies]: Jolt coupling shapes (CPU-uploaded)
        static constexpr u32 SSBO_FLUID_BODY_IMPULSES = 31;  // GPUFluidBodyImpulse[kFluidMaxBodyProxies]: fixed-point reaction accumulators
        static constexpr u32 SSBO_FLUID_VELOCITIES_ALT = 32; // vec4[max]: XSPH/vorticity-corrected velocities (pong)

        // Virtualized geometry cluster pipeline (Nanite-style cluster LOD DAG, issue #629)
        // — VirtualClusterCull.comp / VirtualMeshGBuffer.glsl
        static constexpr u32 SSBO_VIRTUAL_CLUSTERS = 33;      // VirtualClusterGpuRecord[]: cull spheres + cones + geometry windows (all registered meshes pooled)
        static constexpr u32 SSBO_VIRTUAL_GROUPS = 34;        // VirtualGroupGpuRecord[]: LOD spheres + monotone DAG errors
        static constexpr u32 SSBO_VIRTUAL_INSTANCES = 35;     // VirtualInstanceGpuRecord[]: per-frame instance transforms + mesh ranges
        static constexpr u32 SSBO_VIRTUAL_DRAW_COMMANDS = 36; // DrawElementsIndirectCommand[]: compacted by the cull compute, segmented per instance
        static constexpr u32 SSBO_VIRTUAL_DRAW_ARGS = 37;     // VirtualDrawArgs[instance]: draw count (also bound as GL_PARAMETER_BUFFER) + cull stats
        static constexpr u32 SSBO_VIRTUAL_VISIBLE = 38;       // VirtualVisibleCluster[]: per-draw (instance, cluster) records indexed via gl_BaseInstance
        static constexpr u32 SSBO_VIRTUAL_VERTICES = 39;      // VirtualGpuVertex[]: cluster-owned packed vertices (positionU, normalV)
        // { uint Count; uvec3 DispatchArgs; VirtualVisibleCluster[] }: clusters routed to the
        // software rasterizer. The three words after Count are NOT padding -- they are the
        // raster's indirect dispatch arguments, written on the GPU by VirtualRasterArgs.comp
        // and read by DispatchComputeIndirect at byte offset 4 (issue #1048; the offset is
        // static_asserted in VirtualGeometryPass.cpp). Repurposing them silently drops or
        // multiplies raster workgroups, and a wrong group count on the GPU raises nothing.
        static constexpr u32 SSBO_VIRTUAL_SW_LIST = 40;
        static constexpr u32 SSBO_VIRTUAL_VISBUFFER = 41;    // uvec2[width*height] visibility buffer: .y = depth bits (atomicMin), .x = (visibleSlot << 9 | tri)
        static constexpr u32 SSBO_VIRTUAL_INDICES = 42;      // u32[]: pooled cluster-local index buffer (same GL buffer the MDI path uses as element array)
        static constexpr u32 SSBO_VIRTUAL_GROUP_STATES = 43; // u32[group]: bit0 = page resident (CPU), bit1 = page requested (GPU atomicOr), bit2 = touched for LRU (GPU atomicOr)
        static constexpr u32 SSBO_VIRTUAL_REJECTED = 44;     // { uint Count; pad[3]; VirtualVisibleCluster[] }: clusters the two-phase cull's phase 1 found hidden by the PREVIOUS frame's Hi-Z, re-tested by phase 2 (issue #682)
        // The shader-visible descriptor heap (issue #691). uvec2[] of
        // ARB_bindless_texture handles, indexed by an RHI::HeapOffset that
        // travels to the shader as ordinary UBO data. This is the binding that
        // replaces BINDING ITSELF: under heap-bindless a pass writes an offset
        // instead of calling BindTexture, and the TEX_* constants above survive
        // only as the numbers, promoted from compile-time constants to runtime
        // data (ADR 0011 §1.1). Bound once per frame, never per draw.
        static constexpr u32 SSBO_RESOURCE_HEAP = 45;

        // GPU-pushable shader debug draws (issue #725) — one append channel per
        // primitive type, declared by include/DebugDrawCommon.glsl and drawn by
        // assets/shaders/DebugDrawPrimitives.glsl. Every channel has the SAME
        // 32-byte header (a DrawArraysIndirectCommand followed by Capacity +
        // RequestCount) and differs only in its trailing entry array, so the C++
        // mirror in Renderer/Debug/ShaderDebugDrawTypes.h can describe all seven
        // with one header struct. The channel buffer is bound BOTH as an SSBO
        // here and as the GL_DRAW_INDIRECT_BUFFER of its own draw — the args live
        // at offset 0 precisely so `glDrawArraysIndirect(.., nullptr)` finds them.
        //
        // The order of these seven MUST match ShaderDebugDrawPrimitive's
        // enumerator order (pinned by ShaderDebugDrawContractTest) — the C++ side
        // indexes its channel array by the enumerator and derives the binding as
        // SSBO_DEBUG_DRAW_FIRST + index.
        static constexpr u32 SSBO_DEBUG_DRAW_LINE = 46;
        static constexpr u32 SSBO_DEBUG_DRAW_CIRCLE = 47;
        static constexpr u32 SSBO_DEBUG_DRAW_RECTANGLE = 48;
        static constexpr u32 SSBO_DEBUG_DRAW_AABB = 49;
        static constexpr u32 SSBO_DEBUG_DRAW_BOX = 50;
        static constexpr u32 SSBO_DEBUG_DRAW_CONE = 51;
        static constexpr u32 SSBO_DEBUG_DRAW_SPHERE = 52;

        static constexpr u32 SSBO_DEBUG_DRAW_FIRST = SSBO_DEBUG_DRAW_LINE;
        static constexpr u32 SSBO_DEBUG_DRAW_COUNT = 7;

        // Distance-impostor reflection probes (issue #705): one u32 bitmask
        // per froxel cluster (bit i = probe i's influence sphere overlaps the
        // cluster), written by compute/ReflectionProbeCull.comp, read by the
        // lit passes via include/ReflectionProbes.glsl. Same 32x18x24 grid
        // and slice mapping as the Forward+ light grid.
        static constexpr u32 SSBO_REFLECTION_PROBE_GRID = 53;

        // Virtual Shadow Maps (issue #702) — the GPU-driven page allocator's whole
        // working set. GLSL twin: include/VirtualShadowBuffers.glsl (plus
        // VirtualShadowResources.glsl for the page table and
        // VirtualShadowDrawList.glsl for the cull output, which the depth raster
        // reads from a vertex stage).
        //
        // SSBOs rather than R32UI images throughout, and that is forced rather
        // than preferred: the reference implementation's meta table is R64_UINT
        // and needs int64 IMAGE atomics, which are an extension in GL 4.6.
        // Directional-only page ownership fits in 32 bits, and SSBO atomics are
        // core — so the allocator runs on guaranteed functionality. Only the
        // physical pool stays a texture, because the raster writes it with
        // imageAtomicMin and the lit pass samples it.
        //
        // 57 and 63 are skipped: both are reserved engine-wide for the Vulkan
        // vertex-pull streams (see below).
        //
        // 68..77, the THIRD numbering in one PR: #713's prefix sum owns 54..56
        // and #714's terrain cull owns 58..62 and 65..67 — both landed on master
        // while this branch was in flight, and both collisions would have been
        // quietly wrong rather than loud: those systems rebind per dispatch,
        // whereas VSM binds its ten ONCE in BindWorkingSet() and then runs nine
        // kernels off them, so any foreign dispatch in between would swap the
        // page table out from under a live frame. Now contiguous — the range
        // sits entirely above the reserved vertex-pull (57) / bone-pull (63)
        // slots, so no skip is needed — and bounded by SSBO_BINDING_LIMIT (80,
        // the Mesa ceiling; see the note at the end of this section) via the
        // static_assert there and the reflection test's kHighestKnownSSBOBinding.
        static constexpr u32 SSBO_VSM_PAGE_TABLE = 68;     // virtual page -> flags + physical page
        static constexpr u32 SSBO_VSM_META_TABLE = 69;     // physical page -> owning virtual page
        static constexpr u32 SSBO_VSM_HPB = 70;            // dirty-flag pyramid, 7 mips x 16 clip levels
        static constexpr u32 SSBO_VSM_REQUESTS = 71;       // allocation requests appended by the marker
        static constexpr u32 SSBO_VSM_FREE_PAGES = 72;     // free list + evictable (not-visited) list
        static constexpr u32 SSBO_VSM_INVALIDATIONS = 73;  // dynamic-caster bounds to re-dirty
        static constexpr u32 SSBO_VSM_CULL_INSTANCES = 74; // cull input, one per submitted caster
        static constexpr u32 SSBO_VSM_DRAW_INSTANCES = 75; // cull output, one per (caster x clip level)
        static constexpr u32 SSBO_VSM_DRAW_COMMANDS = 76;  // DrawElementsIndirectCommand per caster batch
        static constexpr u32 SSBO_VSM_STATS = 77;          // page counters, read back one frame late

        // The ONE binding issue #703 (local-light virtual shadow pages) had to
        // add, and it is called out here because the space is nearly gone: the
        // UBO namespace has ONE slot left under the GL 4.6 minimum of 84
        // (UBO_BINDING_LIMIT is 83), and two separate PRs already collided in
        // this SSBO range mid-flight, once SILENTLY (#818's overlap compiled
        // side by side and only the runtime would have noticed).
        //
        // Everything else #703 needed rode an existing buffer — the local pages
        // are appended to SSBO_VSM_PAGE_TABLE, the local pyramids to
        // SSBO_VSM_HPB, the local requests share SSBO_VSM_REQUESTS with a bit in
        // the record, and the local draws share SSBO_VSM_DRAW_INSTANCES /
        // _COMMANDS with disjoint ranges. This one could not: the per-layer
        // projections are ~40 KB, past the GL 4.6 minimum UBO size (16 KB), so
        // they cannot live in a uniform block, and no existing SSBO holds
        // anything with a compatible lifetime.
        //
        // Layout note for the next reader: the block has a FIXED header (three
        // uint[256] arrays) before its unsized tail, because std430 allows only
        // the last member to be unsized. GLSL twin: the VSMLocalLights block in
        // include/VirtualShadowResources.glsl.
        static constexpr u32 SSBO_VSM_LOCAL_LIGHTS = 78; // per-layer projections + per-layer frame state

        // Realtime DDGI sparsity + GPU relocation (issue #707). ONE storage
        // binding, and ZERO new UBO bindings — the per-cascade lattice arrays
        // ride inside the existing DDGIVolumeUBO (binding 51) at 512 B, which
        // is what keeps the one remaining UBO slot free for whoever needs it
        // next. Read the SSBO_VSM_LOCAL_LIGHTS note above before adding more.
        //
        // The block has a FIXED 32-byte header followed by an unsized tail, the
        // same shape as SSBO_VSM_LOCAL_LIGHTS and the terrain-VT kernels:
        //
        //   header — DDGIStats, a handful of per-frame counters (live / relit /
        //   captured probes). Cleared by the CPU every frame (the header only,
        //   never the tail), atomicAdd'ed by three kernels, and where the
        //   "active probes is a small fraction of the dense grid" claim is
        //   MEASURED rather than asserted. C++ twin: DDGIProbeUpdatePass::
        //   ProbeStats.
        //
        //   tail — DDGIProbeAux[totalProbes], one record per probe across ALL
        //   cascades: the last frame a shaded pixel (or another probe's hit
        //   point) requested it, its GPU-computed classification, and the #751
        //   bounce-coverage accumulator. This is the sparsity HISTORY and must
        //   survive across frames. C++ twin: DDGIProbeUpdatePass::
        //   ProbeAuxRecordGPU.
        //
        // Both halves are read back ONLY by the explicit diagnostics entry
        // point — never inside DDGIProbeUpdatePass::Execute, which is
        // acceptance criterion 3 of #707.
        //
        // History, because this family has moved three times: 79/80 while #707
        // was in review; 82/83 when #715's terrain virtual texture landed on
        // master first and took 79-81 (the collision merged CLEANLY — the two
        // blocks are in different parts of this file, so git produced a header
        // with two constants per slot and nothing caught it until
        // SSBOSlotUniqueness learned both families); and 6 since issue #1015,
        // when 82/83 turned out to be above what Mesa drivers expose
        // (SSBO_BINDING_LIMIT below). The two bindings folded into one because
        // the namespace had no two free numbers, and the counters were a
        // 32-byte block that had no reason to be a buffer of its own. When
        // rebasing a branch that claims bindings, diff the slot NUMBERS
        // against master, not just the files git reports as conflicting.
        //
        // 6 is also UBO_SHADOW (ShadowData), which DDGI_Relight.glsl declares
        // alongside this block. That is legal on both backends: GL keeps the
        // namespaces disjoint, and the Vulkan backend maps each resource KIND
        // with its own VK_SPIRV_RESOURCE_TYPE_* mask (VulkanPipelineBuilder::
        // BuildBindingMappings, amendment (29)), so a UBO and an SSBO at one
        // number never share a descriptor mapping. Particle_Billboard_GPU.glsl
        // has declared SSBO 0 + UBO 0 + sampler 0 since #691 on that basis.
        static constexpr u32 SSBO_DDGI_PROBE_AUX = 6; // { DDGIStats header; DDGIProbeAux[totalProbes] }

        // GPU prefix-sum / parallel scan (issue #713). Bound by
        // `GPUPrefixSum::ExclusiveScanInPlace` immediately before each of its
        // dispatches and never left bound — the scan is a leaf utility with no
        // engine-global published state, so these three numbers are private to
        // it and to `compute/PrefixSum_*.comp`.
        //
        // VALUES is scanned IN PLACE, which is safe precisely because each
        // invocation reads and writes exactly one index (its own): there is no
        // cross-invocation aliasing to order. That is what lets the recursion
        // over block totals run without a second ping-pong buffer per level.
        static constexpr u32 SSBO_PREFIX_SUM_VALUES = 54;     // u32[count]: scanned in place
        static constexpr u32 SSBO_PREFIX_SUM_BLOCK_SUMS = 55; // u32[workGroupCount]: this level's per-group totals
        static constexpr u32 SSBO_PREFIX_SUM_TOTAL = 56;      // u32[1]: grand total, written at the bottom level only

        // GPU terrain LOD quadtree (issue #714). The descent is a persistent
        // worklist: two ping-pong node lists whose roles swap every level, a
        // state block holding the counters AND both indirect-argument triples,
        // and three products (visible nodes, split map, LOD level map). All
        // eight are bound only while a Terrain*.comp kernel or a terrain draw is
        // in flight, but they get their own numbers rather than reusing an
        // unrelated system's the way the two-phase instance cull does — terrain
        // draws are ordinary scene geometry and share the frame with everything.
        //
        // NOT contiguous, deliberately. #714 and #713 were developed in parallel
        // and both took 54-56; #713 landed first (as #819) so it keeps them, and
        // only the three that collided moved — to 65-67 rather than 63-64, which
        // are spoken for (SSBO_BONE_PULL, and the reservation note below keeps
        // 63/64 clear of the sampler namespace). The five uncontested slots kept
        // their numbers so the diff shows the collision rather than hiding it in
        // a wholesale renumber.
        static constexpr u32 SSBO_TERRAIN_NODE_BOUNDS = 65;   // vec2[node]: world-space min/max Y, level-major
        static constexpr u32 SSBO_TERRAIN_NODE_LIST_IN = 66;  // uint[]: this level's pending packed node coords
        static constexpr u32 SSBO_TERRAIN_NODE_LIST_OUT = 67; // uint[]: children appended for the next level
        static constexpr u32 SSBO_TERRAIN_CULL_STATE = 58;    // TerrainGpuCullState: counters + dispatch args (also bound as GL_DISPATCH_INDIRECT_BUFFER)
        static constexpr u32 SSBO_TERRAIN_VISIBLE_NODES = 59; // uvec2[]: (packed coord, packed seam deltas), read by the terrain vertex stage via gl_InstanceIndex
        static constexpr u32 SSBO_TERRAIN_SPLIT_MAP = 60;     // uint[node]: 1 = this node split this frame
        static constexpr u32 SSBO_TERRAIN_LOD_MAP = 61;       // uint[(1<<depth)^2]: selected level per finest-node texel
        static constexpr u32 SSBO_TERRAIN_DRAW_ARGS = 62;     // DrawElementsIndirectCommand (also bound as GL_DRAW_INDIRECT_BUFFER, so it must be its own buffer at offset 0)

        // Terrain adaptive virtual texturing (issue #715). Three buffers on
        // ONE binding, and NO new UBO — deliberately: the UBO namespace has
        // exactly one free slot under the GL 4.6 minimum of 84
        // (UBO_BINDING_LIMIT is 83), and a feature that wants a per-dispatch
        // parameter block has no business spending the last one. The bake and
        // indirection kernels read their parameters from a fixed HEADER at the
        // front of their own SSBO instead, and the shading-side parameters
        // ride the existing UBO_TERRAIN (10) block as three appended vec4s.
        //
        // The three buffers that share this number, and why sharing is safe:
        //
        //   TerrainVTFeedback — uint[feedbackW*feedbackH], written by the
        //     terrain FRAGMENT stage. Rebound by CommandDispatch immediately
        //     before EVERY terrain draw (never published once and trusted).
        //   TerrainVTBake — params header + VTBakeRequest[], read by
        //     TerrainVTTileBake.comp and TerrainVTCompressBC7.comp. Bound by
        //     TerrainVirtualTexture::BakeTiles immediately before its own
        //     dispatch pair.
        //   TerrainVTIndirectionUpdates — window header + VTIndirectionUpdate[],
        //     read by TerrainVTIndirectionWrite/Fill.comp. Bound by
        //     PublishIndirection immediately before its dispatches.
        //
        // No VT shader declares more than one of the three, every user rebinds
        // before it reads, and all three live inside the terrain's own
        // TerrainVirtualTexture::Update / draw — the dispatch-local pattern the
        // two-phase instance cull uses at 18/19. What would break it: a kernel
        // that needs two of the buffers bound at once, or a consumer that
        // relies on a binding surviving from an earlier pass. Neither exists;
        // TerrainVTCompressBC7 reads the bake header "still bound" only because
        // BakeTiles bound it moments earlier in the same function.
        //
        // These were 79/80/81 until issue #1015: 80 and 81 are above the Mesa
        // SSBO ceiling (SSBO_BINDING_LIMIT below), so on the AMD CI box every
        // VT kernel failed to compile. 79 was the one number the family could
        // keep, and the namespace had no free ones to give.
        static constexpr u32 SSBO_TERRAIN_VT = 79; // feedback (fragment) / bake params / indirection updates — rebound per use

        // A bound coat's per-frame deformation (issue #1427): the root
        // transforms, guide weights and guide displacements GroomStrand.glsl's
        // VERTEX stage evaluates the coat from (include/GroomStrandDeform.glsl).
        //
        // THE SAME NUMBER AS SSBO_TERRAIN_VT, ON PURPOSE, and spelled as an
        // alias of it rather than as a second 79 so SSBOSlotUniqueness still
        // sees one name per number: this is the "share a dispatch-local number
        // with buffers that are rebound before every use" route the
        // SSBO_GPU_STATS note leaves as the only one open. The sharing holds
        // for the same reasons the three VT buffers' does:
        //
        //   * GroomRenderPass binds a buffer here immediately before EVERY
        //     strand draw — the coat's own, or a one-record placeholder for a
        //     draw that reads nothing — and never relies on it surviving;
        //   * every VT user rebinds before its own reads (CommandDispatch
        //     before each terrain draw, BakeTiles / PublishIndirection before
        //     their dispatches), so a groom draw between them changes nothing
        //     they see;
        //   * GroomStrand.glsl declares nothing else at 79 in any namespace
        //     (UBO_PREFIX_SUM is 79 too, and only the prefix-sum kernels read
        //     it), so Vulkan's single-set model has no collision to resolve.
        //
        // What would break it: a terrain or groom consumer that reads 79
        // without binding it first, or a shader that declares two of these
        // blocks. Neither exists.
        static constexpr u32 SSBO_GROOM_DEFORMATION = SSBO_TERRAIN_VT;

        // The structured GPU readback-stats channel (issue #721). ONE 144-byte
        // block -- overflow-flag word, enable gate, frame index, 32 counter
        // slots -- that any GPU-driven pass may atomicAdd into, copied each frame
        // into a fenced device-to-host ring. GLSL twin:
        // include/GPUReadbackStats.glsl. C++ side: Renderer/Debug/GPUReadbackStats.h.
        //
        // 64, AND IT WAS THE LAST NUMBER AVAILABLE. Read the SSBO_VSM_LOCAL_LIGHTS
        // note above first: this namespace is not merely tight, it is FULL.
        // Every value 0..79 (SSBO_BINDING_LIMIT, exclusive — the Mesa ceiling,
        // NOT the 84 the UBO namespace gets) is claimed by *some* namespace; 57
        // and 63 are reserved engine-wide for the Vulkan vertex-pull streams;
        // and 64 was the only number never claimed as an SSBO -- it is
        // TEX_DDGI_VISIBILITY in the SAMPLER namespace.
        //
        // Reusing a number across namespaces is legal on GL (three disjoint
        // namespaces) and legal on Vulkan too, EXCEPT inside a single shader:
        // on Vulkan's single-set model a shader that reads sampler 64 and
        // storage 64 is a real collision -- that is precisely why
        // TEX_DDGI_VISIBILITY moved off 57 in issue #691 (ADR
        // item A2). Sampler 64 is read only through include/DDGICommon.glsl, so
        // the constraint has a checkable form: NO shader may include both
        // DDGICommon.glsl and GPUReadbackStats.glsl. That is asserted by
        // GPUReadbackStatsLayoutTest.NoStatsConsumerAlsoSamplesBinding64, and it
        // is the thing that will stop you if you try to publish counters from a
        // GI pass. The fix then is to renumber one side, not to delete the test.
        //
        // NOTHING IS LEFT AFTER THIS. The next feature that wants a buffer
        // binding has to either ride an existing block (the way #703, #707 and
        // #1015 did) or share a dispatch-local number with buffers that are
        // rebound before every use (the way the terrain VT does at 79).
        // Renumbering upward is NOT an option any more: 80 is a hard ceiling,
        // see SSBO_BINDING_LIMIT. Say so in your issue before you start.
        static constexpr u32 SSBO_GPU_STATS = 64;

        // The engine-wide Vulkan vertex-pull pair (ADR 0011 §5; issue #691,
        // ADR items A2/A3). On the Vulkan backend pipelines
        // carry no vertex-input state — a shader's OLO_VULKAN branch reads its
        // vertex data from these readonly SSBOs by gl_VertexIndex, and
        // VulkanRendererAPI::AssembleAndPushRootData maps each binding to the
        // draw's VAO streams (never to VulkanBindingState's published
        // buffers):
        //   57 = "OloVertexPull" — vertex stream 0 (the geometry stream every
        //        pulling shader reads; positions/normals/uvs).
        //   63 = "OloBonePull"   — vertex stream 1: whatever the VAO's second
        //        buffer holds. Bone influences are its NAMESAKE tenant
        //        (MeshSource's {uvec4 BoneIDs, vec4 Weights} — the 5 skinned
        //        shaders read 4 uint-bitcast + 4 float lanes, stride 8), but
        //        any second-stream VAO rides it: FoliageRenderer's 48-byte
        //        per-instance card records and ParticleBatchRenderer's 96-byte
        //        billboard instance records pull it by gl_InstanceIndex
        //        (issue #691); PBR_MultiLight.glsl's baked-lightmap UV2 stream
        //        (MeshSource's parallel vec2-per-vertex m_LightmapUVs buffer)
        //        rides it too (issue #866). The lightmap tenancy is safe
        //        because it is per-mesh MUTUALLY EXCLUSIVE with bones —
        //        MeshSource::Build only ever fills stream 1 with one of the
        //        two (!HasSkeleton() gates the lightmap buffer, HasSkeleton()
        //        gates the bone buffer) — and PBR_MultiLight.glsl (the only
        //        lightmap-sampling shader in v1) is never the shader bound for
        //        a skinned draw, so no single compiled shader ever declares
        //        binding 63 with two conflicting meanings. If a future mesh
        //        ever needs BOTH bone influences and a lightmap UV2 stream at
        //        once, this reuse breaks and a genuine third reserved number
        //        must be minted instead.
        // A VAO with fewer streams than a bound shader pulls resolves the
        // missing binding to the null (zero) address — deterministic zeros +
        // the draw path's warn-once, never a crash. Both numbers are RESERVED
        // engine-wide: nothing else may claim SSBO 57/63, and 63/64 stay out
        // of the sampler namespace too (the A2 renumber's lesson — see
        // TEX_DDGI_VISIBILITY above). GL never binds these numbers: the
        // attribute path serves the same streams through vertex-input state.
        static constexpr u32 SSBO_VERTEX_PULL = 57; // "OloVertexPull" — VAO stream 0 (Vulkan-only)
        static constexpr u32 SSBO_BONE_PULL = 63;   // "OloBonePull" — VAO stream 1, bone influences (Vulkan-only)

        // The SSBO namespace's ceiling, EXCLUSIVE: every SSBO_* above must be
        // strictly below it. This is 80, not the 84 the UBO namespace gets,
        // and the difference is not a typo (issue #1015).
        //
        // GL 4.6 guarantees only 8 for GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS;
        // what drivers actually expose is a product of per-stage limits. Mesa
        // gallium drivers (radeonsi on the AMD CI box, but every Mesa driver
        // with 16 SSBOs per stage) report 5 graphics stages x 16 = 80 —
        // compute is not counted. NVIDIA reports 96, which is why bindings
        // 80..83 compiled and ran on every dev box for months and failed only
        // on the self-hosted AMD runner, where the GLSL compiler rejects the
        // shader outright:
        //
        //   layout(binding = 82) for 1 SSBOs exceeds the maximum number of
        //   SSBO binding points (80)
        //
        // and glBindBufferBase on an index >= 80 is GL_INVALID_VALUE. In Debug
        // the failed compile is an OLO_CORE_ASSERT in Renderer3D::Init, which
        // took down 212 test processes at once; in Release it left DDGI with
        // no kernel and the terrain VT with no bake.
        //
        // Sized as a COUNT like UBO_BINDING_LIMIT: compare with `<`. The
        // per-constant static_assert below is the compile-time half of the
        // guard; OpenGLRendererAPI::Init queries the driver's real value and
        // logs one OLO_CORE_ERROR when it is below this, which is the runtime
        // half — and the ONLY line you will see on a driver that exposes fewer.
        static constexpr u32 SSBO_BINDING_LIMIT = 80;

        // The highest slot any SSBO_* claims, derived rather than hand-picked
        // for the same reason UBO_BINDING_LIMIT is: a hand-picked "top"
        // constant silently stops covering the range when a family is added
        // above it (the reflection test's kHighestKnownSSBOBinding had to be
        // re-pointed six times). SSBO_VERTEX_PULL / SSBO_BONE_PULL are
        // included: GL never binds them, but they are claimed numbers.
        static constexpr u32 SSBO_HIGHEST_BINDING = std::max({ SSBO_GPU_PARTICLES, SSBO_ALIVE_INDICES, SSBO_COUNTERS, SSBO_FREE_LIST, SSBO_INDIRECT_DRAW,
                                                               SSBO_EMIT_STAGING, SSBO_SNOW_DEFORMERS, SSBO_LIGHT_PROBES, SSBO_FPLUS_POINT_LIGHTS,
                                                               SSBO_FPLUS_SPOT_LIGHTS, SSBO_FPLUS_LIGHT_INDICES, SSBO_FPLUS_LIGHT_GRID, SSBO_FPLUS_GLOBAL_INDEX,
                                                               SSBO_GPU_PARTICLES_PREV, SSBO_INSTANCE_DATA, SSBO_INSTANCE_CULL_INPUT, SSBO_INSTANCE_DRAW_INDIRECT,
                                                               SSBO_FPLUS_SPHERE_AREA_LIGHTS, SSBO_AUTO_EXPOSURE_HISTOGRAM, SSBO_AUTO_EXPOSURE_STATE,
                                                               SSBO_FLUID_POSITIONS, SSBO_FLUID_VELOCITIES, SSBO_FLUID_PREDICTED_A, SSBO_FLUID_PREDICTED_B,
                                                               SSBO_FLUID_AUX, SSBO_FLUID_GRID_HEAD, SSBO_FLUID_GRID_NEXT, SSBO_FLUID_COUNTERS,
                                                               SSBO_FLUID_EMIT_STAGING, SSBO_FLUID_BODY_PROXIES, SSBO_FLUID_BODY_IMPULSES, SSBO_FLUID_VELOCITIES_ALT,
                                                               SSBO_VIRTUAL_CLUSTERS, SSBO_VIRTUAL_GROUPS, SSBO_VIRTUAL_INSTANCES, SSBO_VIRTUAL_DRAW_COMMANDS,
                                                               SSBO_VIRTUAL_DRAW_ARGS, SSBO_VIRTUAL_VISIBLE, SSBO_VIRTUAL_VERTICES, SSBO_VIRTUAL_SW_LIST,
                                                               SSBO_VIRTUAL_VISBUFFER, SSBO_VIRTUAL_INDICES, SSBO_VIRTUAL_GROUP_STATES, SSBO_VIRTUAL_REJECTED,
                                                               SSBO_RESOURCE_HEAP, SSBO_DEBUG_DRAW_LINE, SSBO_DEBUG_DRAW_CIRCLE, SSBO_DEBUG_DRAW_RECTANGLE,
                                                               SSBO_DEBUG_DRAW_AABB, SSBO_DEBUG_DRAW_BOX, SSBO_DEBUG_DRAW_CONE, SSBO_DEBUG_DRAW_SPHERE,
                                                               SSBO_REFLECTION_PROBE_GRID, SSBO_VSM_PAGE_TABLE, SSBO_VSM_META_TABLE, SSBO_VSM_HPB,
                                                               SSBO_VSM_REQUESTS, SSBO_VSM_FREE_PAGES, SSBO_VSM_INVALIDATIONS, SSBO_VSM_CULL_INSTANCES,
                                                               SSBO_VSM_DRAW_INSTANCES, SSBO_VSM_DRAW_COMMANDS, SSBO_VSM_STATS, SSBO_VSM_LOCAL_LIGHTS,
                                                               SSBO_DDGI_PROBE_AUX, SSBO_PREFIX_SUM_VALUES, SSBO_PREFIX_SUM_BLOCK_SUMS, SSBO_PREFIX_SUM_TOTAL,
                                                               SSBO_TERRAIN_NODE_BOUNDS, SSBO_TERRAIN_NODE_LIST_IN, SSBO_TERRAIN_NODE_LIST_OUT,
                                                               SSBO_TERRAIN_CULL_STATE, SSBO_TERRAIN_VISIBLE_NODES, SSBO_TERRAIN_SPLIT_MAP, SSBO_TERRAIN_LOD_MAP,
                                                               SSBO_TERRAIN_DRAW_ARGS, SSBO_TERRAIN_VT, SSBO_GPU_STATS, SSBO_VERTEX_PULL, SSBO_BONE_PULL });
        static_assert(SSBO_HIGHEST_BINDING < SSBO_BINDING_LIMIT,
                      "An SSBO_* binding is at or above SSBO_BINDING_LIMIT (80). Mesa drivers expose exactly 80 "
                      "storage-buffer binding points (5 graphics stages x 16), so the shader will not compile on "
                      "the AMD CI box (issue #1015). Fold the buffer into an existing block or share a "
                      "dispatch-local number; do not raise the limit.");
        static_assert(SSBO_BINDING_LIMIT <= MIN_GUARANTEED_BUFFER_BINDINGS,
                      "SSBO_BINDING_LIMIT must not exceed the bind-state mirrors sized by MIN_GUARANTEED_BUFFER_BINDINGS");

        // =============================================================================
        // TYPE ALIASES FOR CONVENIENCE
        // =============================================================================

        using CameraUBO = UBOStructures::CameraUBO;
        using MultiLightData = UBOStructures::MultiLightData;
        using MultiLightUBO = UBOStructures::MultiLightUBO;
        using PBRMaterialUBO = UBOStructures::PBRMaterialUBO;
        using ModelUBO = UBOStructures::ModelUBO;
        using AnimationUBO = UBOStructures::AnimationUBO;
        using IBLParametersUBO = UBOStructures::IBLParametersUBO;
        using IBLAdvancedParamsUBO = UBOStructures::IBLAdvancedParamsUBO;
        using CubemapBlendParamsUBO = UBOStructures::CubemapBlendParamsUBO;
        using ShadowUBO = UBOStructures::ShadowUBO;
        using TerrainUBO = UBOStructures::TerrainUBO;
        using TerrainCullUBO = UBOStructures::TerrainCullUBO;
        using LightProbeVolumeUBO = UBOStructures::LightProbeVolumeUBO;
        using LightmapUBO = UBOStructures::LightmapUBO;
        using BrushPreviewUBO = UBOStructures::BrushPreviewUBO;
        using FoliageUBO = UBOStructures::FoliageUBO;
        using DecalUBO = UBOStructures::DecalUBO;
        using WaterUBO = UBOStructures::WaterUBO;
        using GTAOUBO = UBOStructures::GTAOUBO;

        // =============================================================================
        // BINDING NAME VALIDATION
        // Keeps name-matching rules co-located with the binding constants so they
        // cannot drift out of sync.
        // =============================================================================

        static bool IsKnownUBOBinding(u32 binding, std::string_view name)
        {
            switch (binding)
            {
                case UBO_CAMERA:
                    return name.contains("Camera") || name.contains("camera");
                case UBO_MATERIAL:
                    return name.contains("Material") || name.contains("material") ||
                           name.contains("Particle") || name.contains("particle");
                case UBO_PARTICLE_MESH_INSTANCE:
                    return name == "MeshInstanceData";
                case UBO_ANIMATION:
                    return name.contains("Animation") || name.contains("animation") ||
                           name.contains("Bone") || name.contains("bone");
                case UBO_ANIMATION_PREV:
                    return name.contains("PrevBone") || name.contains("prevBone") ||
                           name.contains("PreviousBone") || name.contains("previousBone");
                case UBO_MULTI_LIGHTS:
                    return name.contains("MultiLight") || name.contains("multiLight");
                case UBO_SHADOW:
                    return name.contains("Shadow") || name.contains("shadow");
                case UBO_USER_0:
                    return true; // PostProcess
                case UBO_USER_1:
                    return true; // MotionBlur
                case UBO_SSAO:
                    return name.contains("SSAO") || name.contains("ssao");
                case UBO_TERRAIN:
                    return name.contains("Terrain") || name.contains("terrain");
                case UBO_BRUSH_PREVIEW:
                    return name.contains("Brush") || name.contains("brush");
                case UBO_FOLIAGE:
                    return name.contains("Foliage") || name.contains("foliage");
                case UBO_SNOW:
                    return name.contains("Snow") || name.contains("snow");
                case UBO_SSS:
                    // TWO OCCUPANTS, BOTH SUBSURFACE-SCATTERING PASSES, NEVER IN
                    // THE SAME SHADER. `SSSParams` is snow's wrap-lighting blur
                    // (SSS_Blur.glsl); `SkinDiffusionParams` is the skin
                    // diffusion (#1241, SkinDiffusion.glsl). The uniform-buffer
                    // namespace is FULL -- UBO_TERRAIN_BRUSH (83) is the last
                    // binding below the GL 4.6 floor of 84 -- so a new pass with
                    // a block of its own has no number left to claim, and
                    // sharing a pass-local slot with a pass it cannot coexist
                    // with in one shader is the arrangement UBO_USER_0 already
                    // documents. Each pass binds its own buffer before its own
                    // draw; the rule that has to hold is the within-shader one.
                    return name.contains("SSS") || name.contains("sss") ||
                           name == "SkinDiffusionParams";
                case UBO_WIND:
                    return name.contains("Wind") || name.contains("wind");
                case UBO_SNOW_ACCUMULATION:
                    return name.contains("SnowAccumulation") || name.contains("snowAccumulation");
                case UBO_FOG:
                    return name.contains("Fog") || name.contains("fog");
                case UBO_PRECIPITATION:
                    return name.contains("Precipitation") || name.contains("precipitation");
                case UBO_PRECIPITATION_SCREEN:
                    return name.contains("PrecipitationScreen") || name.contains("precipitationScreen");
                case UBO_FOG_VOLUMES:
                    return name.contains("FogVolumes") || name.contains("fogVolumes");
                case UBO_DECAL:
                    return name.contains("Decal") || name.contains("decal");
                case UBO_LIGHT_PROBES:
                    return name.contains("LightProbe") || name.contains("lightProbe");
                case UBO_LIGHTMAP:
                    return name.contains("Lightmap") || name.contains("lightmap");
                case UBO_WATER:
                    return name.contains("Water") || name.contains("water");
                case UBO_WATER_DISTURBANCE:
                    return name.contains("WaterDisturbance") || name.contains("waterDisturbance");
                case UBO_SHADER_GRAPH:
                    return name.contains("ShaderGraph") || name.contains("shaderGraph");
                case UBO_FORWARD_PLUS:
                    return name.contains("ForwardPlus") || name.contains("forwardPlus");
                case UBO_BOOT:
                    return name.contains("Boot") || name.contains("boot");
                case UBO_SELECTION_OUTLINE:
                    return name.contains("SelectionOutline") || name.contains("selectionOutline");
                case UBO_GTAO:
                    return name.contains("GTAO") || name.contains("gtao");
                case UBO_JUMP_FLOOD:
                    return name.contains("JumpFlood") || name.contains("jumpFlood");
                case UBO_DEFERRED_LIGHTING:
                    return name.contains("DeferredLighting") || name.contains("deferredLighting");
                case UBO_TAA:
                    return name.contains("TAA") || name.contains("taa") ||
                           name.contains("TemporalAA") || name.contains("temporalAA");
                case UBO_DRS:
                    return name.contains("DRS") || name.contains("DynamicResolution") ||
                           name.contains("dynamicResolution");
                case UBO_PREVIEW:
                    return name.contains("Preview") || name.contains("preview");
                case UBO_SH_COEFFICIENTS:
                    return name.contains("SHCoefficient") || name.contains("shCoefficient") ||
                           name.contains("SHCoeff") || name.contains("shCoeff");
                case UBO_UNDERWATER:
                    return name.contains("Underwater") || name.contains("underwater");
                case UBO_SSR:
                    return name.contains("SSR") || name.contains("ssr");
                case UBO_STAR_NEST_SKY:
                    return name.contains("StarNest") || name.contains("starNest");
                case UBO_SSGI:
                    return name.contains("SSGI") || name.contains("ssgi");
                case UBO_CONTACT_SHADOW:
                    return name.contains("ContactShadow") || name.contains("contactShadow");
                case UBO_MOTION_BLUR_PARAMS:
                    return name.contains("MotionBlur") || name.contains("motionBlur");
                case UBO_PLANAR_REFLECTION:
                    return name.contains("PlanarReflection") || name.contains("planarReflection");
                case UBO_UPSCALER:
                    return name.contains("CAS") || name.contains("cas") ||
                           name.contains("RCAS") || name.contains("rcas") ||
                           name.contains("Upscaler") || name.contains("upscaler");
                case UBO_EASU:
                    return name.contains("EASU") || name.contains("easu");
                case UBO_FROXEL_FOG:
                    return name.contains("FroxelFog") || name.contains("froxelFog");
                case UBO_FLUID:
                case UBO_FLUID_RENDER:
                    return name.contains("Fluid") || name.contains("fluid");
                case UBO_VIRTUAL_DRAW:
                    return name.contains("VirtualDraw");
                case UBO_VIRTUAL_DEBUG:
                    return name.contains("VirtualDebug");
                case UBO_DDGI:
                    return name.contains("DDGI");
                case UBO_ATMOSPHERE_SKY:
                    return name.contains("AtmosphereSky") || name.contains("atmosphereSky");
                case UBO_CLOUDSCAPE:
                    return name.contains("Cloudscape") || name.contains("cloudscape");
                case UBO_ATMOSPHERE_SHADING:
                    return name.contains("AtmosphereShading") || name.contains("atmosphereShading");
                case UBO_IMPOSTOR_BAKE:
                    return name.contains("ImpostorBake") || name.contains("impostorBake");
                case UBO_DEBUG_DRAW:
                    return name.contains("DebugDraw") || name.contains("debugDraw");
                case UBO_REFLECTION_PROBES:
                    return name.contains("ReflectionProbe") || name.contains("reflectionProbe");
                case UBO_AUTO_EXPOSURE:
                    return name.contains("AutoExposure") || name.contains("autoExposure");
                case UBO_HZB:
                    return name.contains("HZB") || name.contains("hzb");
                case UBO_GTAO_DENOISE:
                    return name.contains("GTAODenoise") || name.contains("gtaoDenoise");
                case UBO_SPHERE_PROXY_AO:
                    return name.contains("SphereProxyAO") || name.contains("sphereProxyAO");
                case UBO_RAY_TRACING:
                    // ReSTIR DI (issue #1140) refills this binding per dispatch
                    // like every other tenant here, but its block is named for
                    // the tier rather than for the mechanism. Renaming it to
                    // match the pattern would be worse: the name a shader author
                    // reads should say WHICH tier's parameters these are, and
                    // this binding has four tenants already.
                    return name.contains("RayTracing") || name.contains("rayTracing") ||
                           name.contains("ReSTIR");
                // Issue #691 compute bare-uniform sweep.
                case UBO_PARTICLE_SIM:
                    return name.contains("ParticleSim") || name.contains("particleSim");
                case UBO_WIND_GENERATE:
                    return name.contains("WindGenerate") || name.contains("windGenerate");
                case UBO_SNOW_COMPUTE:
                    return name.contains("SnowCompute") || name.contains("snowCompute");
                case UBO_TERRAIN_EROSION:
                    return name.contains("TerrainErosion") || name.contains("terrainErosion");
                case UBO_TERRAIN_BRUSH:
                    return name.contains("TerrainBrush") || name.contains("terrainBrush");
                case UBO_LIGHT_CULLING:
                    return name.contains("LightCulling") || name.contains("lightCulling");
                case UBO_VIRTUAL_CLUSTER_CULL:
                    return name.contains("VirtualClusterCull") || name.contains("virtualClusterCull");
                case UBO_VIRTUAL_RASTER:
                    return name.contains("VirtualRaster") || name.contains("virtualRaster");
                case UBO_INSTANCE_CULL:
                    return name.contains("InstanceCull") || name.contains("instanceCull") || name == "CrowdCullParams";
                // Issue #691 — the sweep's completion.
                case UBO_OCEAN_FFT:
                    return name.contains("OceanFFT") || name.contains("oceanFFT");
                case UBO_CLOUD_NOISE_GEN:
                    return name.contains("CloudNoiseGen") || name.contains("cloudNoiseGen");
                case UBO_CLOUD_SHADOW_GEN:
                    return name.contains("CloudShadowGen") || name.contains("cloudShadowGen");
                case UBO_PRECIPITATION_FEED:
                    return name.contains("PrecipitationFeed") || name.contains("precipitationFeed");
                case UBO_REFLECTION_PROBE_CULL:
                    return name.contains("ReflectionProbeCull") || name.contains("reflectionProbeCull");
                case UBO_COLORBLIND:
                    return name.contains("ColorBlind") || name.contains("colorBlind");
                case UBO_VIRTUAL_SHADOW:
                case UBO_VIRTUAL_SHADOW_DRAW:
                    return name.contains("VirtualShadow") || name.contains("virtualShadow");
                // Issue #713 — GPU prefix-sum / parallel scan.
                case UBO_PREFIX_SUM:
                    return name.contains("PrefixSum") || name.contains("prefixSum");
                // Issue #714 — GPU terrain LOD quadtree descent.
                case UBO_TERRAIN_CULL:
                    return name.contains("TerrainCull") || name.contains("terrainCull");
                default:
                    return false;
            }
        }

        static bool IsKnownTextureBinding(u32 binding, std::string_view name)
        {
            switch (binding)
            {
                case TEX_DIFFUSE:
                    return name.contains("Diffuse") || name.contains("diffuse") ||
                           name.contains("Albedo") || name.contains("albedo") ||
                           name == "u_Texture" || name == "u_Textures" ||
                           // Slot 0 is also used as generic input for many shaders
                           name.contains("Scene") || name.contains("FontAtlas") ||
                           name.contains("Equirectangular") || name.contains("SSAO") ||
                           // Post-process / fullscreen passes reuse slot 0 with
                           // pass-local input names.
                           name == "u_Current" || name == "u_EntityID" ||
                           name == "u_CurveTexture" || name.contains("Overdraw") ||
                           // Compute dispatches never coexist with a bound material
                           // (the engine rebinds slot 0 per-dispatch, same as
                           // TEX_USER_0-2's documented pass-local reuse) — issue #627.
                           name == "u_HDRColor" || name == "u_ScatterVolume" ||
                           name == "u_ShadowMapCSM" || name == "u_HZB" ||
                           name == "u_Butterfly" || name == "u_H0" ||
                           // DDGI fullscreen-pass pass-local reuse (issue #632).
                           name == "u_Radiance" || name == "u_HitGeo" ||
                           // Cloudscape temporal resolve (issue #633): this
                           // frame's half-res raymarch at the pass-local slot 0
                           // (fullscreen pass, no material bound).
                           name == "u_CloudCurrent" ||
                           // Virtual-geometry debug overlay (issue #629): a fullscreen pass
                           // whose only input is the cluster/LOD/overdraw image, composited
                           // over the lit frame at the end of DeferredLightingPass. Same
                           // pass-local slot-0 reuse as the entries above — no material is
                           // bound during a fullscreen draw.
                           name == "u_VirtualDebugColor" ||
                           // SSR / SSGI temporal resolve (issue #902): the
                           // resolve draw's input is this frame's raw stochastic
                           // signal. Same pass-local slot-0 reuse as the
                           // fullscreen entries above — no material is bound.
                           name == "u_StochasticSignal" ||
                           // SSGI / SSR post-blur (issue #708): the cleanup
                           // filter's input is the temporally resolved signal,
                           // at the same pass-local slot 0 as the resolve's own
                           // input above.
                           name == "u_ResolvedSignal" ||
                           // Ray-traced shadows (issue #1056): the spatial
                           // filter's input is the temporally resolved
                           // visibility. Same pass-local slot-0 reuse as every
                           // fullscreen entry above — no material is bound.
                           name == "u_RayTracedShadowResolved" ||
                           // ReSTIR DI (issue #1140): the four reservoir draws are
                           // fullscreen passes with no material bound, so they reuse the
                           // pass-local low slots the same way every entry above does.
                           // The reservoir is THREE planes, so it takes three of them.
                           name == "u_Reservoir0" ||
                           // The terrain MACRO MAP (issue #1721): a per-terrain
                           // albedo tint + wetness texture sampled by Terrain_PBR
                           // and Terrain_GBuffer. Terrain is never drawn through
                           // the material system, so no material diffuse can
                           // occupy the slot under it — the reasoning that puts
                           // foliage's u_LeafThicknessMap on TEX_METALLIC — and
                           // a dedicated slot would have taken one of the two
                           // indices left for shader-graph textures. Bound
                           // through the tracked route (BindTrackedTexture) so
                           // the next mesh draw's diffuse bind is not skipped.
                           name == "u_TerrainMacroMap";
                case TEX_SPECULAR:
                    // Slot 1 is reused across shader contexts: Metallic/Roughness in PBR,
                    // Depth textures in particle effects, Bloom textures in post-processing,
                    // history / overlay buffers in fullscreen passes.
                    return name.contains("Specular") || name.contains("specular") ||
                           name.contains("Metallic") || name.contains("metallic") ||
                           name.contains("Depth") || name.contains("Bloom") ||
                           // The octahedral impostor's normal+depth atlas
                           // (issue #433), MOVED here from TEX_USER_0 by #1234:
                           // the foliage programs gained image-based ambient, so
                           // TEX_USER_0/1/2 now carry the IBL trio and a
                           // sampler2D on 10 would collide with a samplerCube in
                           // the SAME shader and the same namespace. (It also
                           // matches "Depth" above; naming it is what makes the
                           // move visible rather than accidental.)
                           name == "u_NormalDepthAtlas" ||
                           // The terrain form's rock, scree and open sky (issue #2173).
                           // Terrain is not drawn through the material system: see
                           // TEX_DIFFUSE.
                           name == "u_TerrainSharesMap" ||
                           // Skin diffusion (issue #1241): the vertical pass
                           // reads the UNBLURRED hand-off here so it can output
                           // `blur - original` for the additive blend into scene
                           // colour. Pass-local fullscreen reuse with no material
                           // bound, like every entry around it.
                           name == "u_SkinDiffuseOrigin" ||
                           // The tiling material of a UI panel (#2095), beside u_Texture in
                           // Renderer2D_UI. Pass-local: the 2D overlay binds no other slot.
                           name == "u_Material" ||
                           name == "u_History" || name == "u_FogTexture" ||
                           name == "u_BandTexture" || name == "u_JFAResult" ||
                           name == "u_EntityID" ||
                           // Compute dispatch pass-local reuse (issue #627).
                           name == "u_ShadowAtlas" ||
                           // DDGI fullscreen-pass pass-local reuse (issue #632).
                           name == "u_HitGeo" || name == "u_CaptureGeo" || name == "u_PrevVisibility" ||
                           // DDGI capture VERTEX stage (issue #707). Unlike every other
                           // entry here this one is not a fullscreen pass: DDGI_Capture
                           // rasterizes real geometry, so a material could in principle
                           // occupy slot 1. It cannot here — the capture pass binds its
                           // own units explicitly (0 = caster albedo, 1 = probe data) and
                           // never goes through the material system. The vertex stage
                           // needs it because #707 moved probe-position derivation onto
                           // the GPU: capturing from the lattice point while relight
                           // reconstructs from the RELOCATED one would offset every
                           // cached hit. u_ProbeData is also allowlisted at TEX_HEIGHT
                           // for the #632 fullscreen passes; both are pass-local.
                           name == "u_ProbeData" ||
                           // Cloudscape passes (issue #633): the temporal
                           // resolve samples last frame's history, the
                           // composite samples the resolved half-res clouds —
                           // both pass-local slot-1 reuse in fullscreen draws.
                           name == "u_CloudHistory" || name == "u_CloudResolved" ||
                           // SSR / SSGI temporal resolve (issue #902): the
                           // composite draw samples the resolved signal, the
                           // resolve draw samples last frame's history
                           // (u_History, already listed above). Both are
                           // pass-local slot-1 reuse in fullscreen draws.
                           name == "u_ResolvedSignal" ||
                           // SSGI / SSR denoiser chain (issue #708): the trace-band
                           // guide plane (oct normal + roughness) every guided
                           // stage weights its taps by. Pass-local fullscreen
                           // reuse with no material bound, like the entries
                           // above. It appears at three different slots because
                           // each stage of the chain has a different number of
                           // inputs ahead of it; the NAME is the same because it
                           // is the same texture in all of them.
                           name == "u_Guide" ||
                           // SSGI / SSR composite (issue #708): with a post-blur
                           // in the chain the composite samples the DENOISED
                           // signal rather than the resolved one.
                           name == "u_DenoisedSignal" ||
                           // Ray-traced shadows (issue #1056): the resolve reads
                           // last frame's visibility at u_History (already
                           // listed above) and the filter reads the moment /
                           // depth / blocker-distance plane here.
                           name == "u_RayTracedShadowMoments" ||
                           // ReSTIR DI (issue #1140): the four reservoir draws are
                           // fullscreen passes with no material bound, so they reuse the
                           // pass-local low slots the same way every entry above does.
                           // The reservoir is THREE planes, so it takes three of them.
                           name == "u_Reservoir1";
                case TEX_NORMAL:
                    return name.contains("Normal") || name.contains("normal") ||
                           // The terrain form's added slope (issue #2173), under
                           // terrain only, like u_TerrainSharesMap one slot down.
                           name == "u_TerrainReliefMap" ||
                           // SSGI shared surface-history resolve (#976), pass-local
                           // fullscreen reuse with no material bound.
                           name == "u_SurfaceHistory" ||
                           // The reflection tiers (issue #1325): the indirect
                           // specular term's weight, beside the term itself at
                           // TEX_SPECULAR. Pass-local fullscreen reuse.
                           name == "u_IndirectSpecularWeight" ||
                           // Slot 2 is reused as the velocity input slot for TAA / motion-blur passes.
                           name == "u_Velocity" ||
                           // Compute dispatch pass-local reuse (issue #627).
                           name == "u_HistoryVolume" ||
                           // DDGI fullscreen-pass pass-local reuse (issue #632).
                           name == "u_PrevIrradiance" ||
                           // SSGI / SSR denoiser chain (issue #708) — see the
                           // note at TEX_SPECULAR for why u_Guide appears at
                           // more than one slot.
                           name == "u_Guide" ||
                           // SSGI post-blur (issue #708): the accumulated first
                           // moments, whose alpha carries the history length
                           // that widens the radius on a disocclusion.
                           name == "u_MomentsFirst" ||
                           // ReSTIR DI (issue #1140): the four reservoir draws are
                           // fullscreen passes with no material bound, so they reuse the
                           // pass-local low slots the same way every entry above does.
                           // The reservoir is THREE planes, so it takes three of them.
                           name == "u_Reservoir2";
                case TEX_HEIGHT:
                    return name.contains("Height") || name.contains("height") ||
                           // The published snow map (issue #2165) on terrain and
                           // foliage, which no material is bound under. Its run and
                           // relief maps take the next two slots.
                           name == "u_SnowStateMap" ||
                           name.contains("Displacement") || name.contains("displacement") ||
                           // SSGI shared moments history (#976), pass-local
                           // fullscreen reuse with no material bound.
                           name == "u_FirstMomentsHistory" ||
                           // Slot 3 is reused as the fog-history input slot for the fog pass.
                           name == "u_FogHistory" ||
                           // TAA's surface plane (issue #1256): last frame's
                           // G-Buffer RT3, read for its COVERAGE and MATERIAL
                           // PROFILE channels. Pass-local fullscreen reuse with
                           // no material bound, like the entries around it.
                           name == "u_PrevSurface" ||
                           // GPU path tracer (issue #1055): last frame's first-hit
                           // albedo sum. Pass-local fullscreen reuse with no
                           // material bound, like the entries around it.
                           name == "u_PathTracerAlbedoHistory" ||
                           // Compute dispatch pass-local reuse (issue #627).
                           name == "u_HZBDepth" ||
                           // DDGI fullscreen-pass pass-local reuse (issue #632).
                           name == "u_ProbeData" || name == "u_CurrVisibility" ||
                           // OpenVDB-imported density volume, compute-local reuse
                           // in FroxelFogScatter.comp (issue #724).
                           name == "u_DensityVolume" ||
                           // VRCS classification (issue #683): VRCSClassify.comp
                           // reads scene depth here, mirroring GTAO.comp's
                           // pass-local 3/4/5 so the two compute dispatches keep
                           // the same slot meanings.
                           name == "u_SceneDepth" ||
                           // SSGI post-blur (issue #708): the accumulated second
                           // moments, whose alpha carries the luminance variance
                           // that drives the radius.
                           name == "u_MomentsSecond" ||
                           // Ray-traced shadow temporal resolve (issue #1056):
                           // last frame's moment / depth / blocker-distance
                           // plane. Pass-local fullscreen reuse.
                           name == "u_RayTracedShadowMomentsHistory" ||
                           // ReSTIR DI (issue #1140): the four reservoir draws are
                           // fullscreen passes with no material bound, so they reuse the
                           // pass-local low slots the same way every entry above does.
                           // The reservoir is THREE planes, so it takes three of them.
                           name == "u_RawCandidate" ||
                           name == "u_Surface";
                case TEX_AMBIENT:
                    return name == "u_SnowRunMap" || // see TEX_HEIGHT
                           name.contains("AO") || name.contains("Ambient") ||
                           name.contains("ambient") || name.contains("Occlusion") ||
                           name.contains("occlusion") ||
                           // SSGI shared moments history (#976), pass-local
                           // fullscreen reuse with no material bound.
                           name == "u_SecondMomentsHistory" ||
                           // Compute dispatch pass-local reuse (issue #627).
                           name == "u_ViewNormals" || name == "u_InputDepth" ||
                           // Ray-traced shadow temporal resolve (issue #1056):
                           // this frame's per-light blocker distance, which
                           // feeds OLO_SURFACE_TEST_HIT_DISTANCE. Pass-local
                           // fullscreen reuse.
                           name == "u_RayTracedShadowHitDistance" ||
                           // DDGI fullscreen-pass pass-local reuse (issue #632).
                           name == "u_ProbeData" ||
                           // ReSTIR DI (issue #1140): the four reservoir draws are
                           // fullscreen passes with no material bound, so they reuse the
                           // pass-local low slots the same way every entry above does.
                           // The reservoir is THREE planes, so it takes three of them.
                           name == "u_HistoryReservoir0" ||
                           name == "u_Validity";
                case TEX_EMISSIVE:
                    return name == "u_SnowReliefMap" || // see TEX_HEIGHT
                           name.contains("Emissive") || name.contains("emissive") ||
                           name.contains("Emission") || name.contains("emission") ||
                           // Compute dispatch pass-local reuse (issue #627).
                           name == "u_HilbertLUT" ||
                           // VRCS classification (issue #683): the previous
                           // frame's resolved colour, for the luminance-variance
                           // term. Pass-local, same as u_HilbertLUT above.
                           name == "u_PrevSceneColor" ||
                           // SSGI temporal resolve (issue #708): the trace-band
                           // guide plane, one slot past the four history inputs.
                           // It replaced a read of the full-resolution G-Buffer
                           // normal at TEX_GBUFFER_NORMAL, which is a different
                           // resolution than the signal once the half-res trace
                           // is on. See the note at TEX_SPECULAR.
                           name == "u_Guide" ||
                           // ReSTIR DI (issue #1140): the four reservoir draws are
                           // fullscreen passes with no material bound, so they reuse the
                           // pass-local low slots the same way every entry above does.
                           // The reservoir is THREE planes, so it takes three of them.
                           name == "u_HistoryReservoir1" ||
                           name == "u_MomentsHistory";
                case TEX_ROUGHNESS:
                    return name.contains("Roughness") || name.contains("roughness") ||
                           // VRCS (issue #683): GTAO.comp reads the per-tile
                           // shading-rate image here, one slot past its existing
                           // pass-local 3/4/5. A compute dispatch never coexists
                           // with a bound material, which is what makes the
                           // low-slot reuse above safe and makes this safe too.
                           name == "u_ShadingRate" ||
                           // The terrain form's cover (issue #2173), under terrain only.
                           name == "u_TerrainCoverMap" ||
                           // ReSTIR DI (issue #1140): the four reservoir draws are
                           // fullscreen passes with no material bound, so they reuse the
                           // pass-local low slots the same way every entry above does.
                           // The reservoir is THREE planes, so it takes three of them.
                           name == "u_HistoryReservoir2";
                case TEX_METALLIC:
                    return name.contains("Metallic") || name.contains("metallic") ||
                           // The LEAF THICKNESS map (issue #1234). Foliage is
                           // never metallic, so this slot is definitionally free
                           // on that surface, and the engine already repurposes a
                           // semantic slot per shader this way (PBR_MultiLight's
                           // u_MetallicRoughnessMap sits on TEX_SPECULAR). Unlike
                           // most entries here this is NOT a fullscreen pass —
                           // foliage rasterizes real geometry — but foliage never
                           // goes through the material system, so no material can
                           // occupy the slot underneath it.
                           name == "u_LeafThicknessMap" ||
                           // The tile of open ground (issue #2173), under terrain only.
                           name == "u_TerrainGroundDetail" ||
                           // ReSTIR DI (issue #1140): the four reservoir draws are
                           // fullscreen passes with no material bound, so they reuse the
                           // pass-local low slots the same way every entry above does.
                           // The reservoir is THREE planes, so it takes three of them.
                           name == "u_HistorySurface";
                case TEX_SHADOW:
                    return name.contains("Shadow") || name.contains("shadow");
                case TEX_ENVIRONMENT:
                    return name.contains("Environment") || name.contains("environment") ||
                           name.contains("Skybox") || name.contains("skybox") ||
                           name.contains("Cubemap");
                case TEX_REFLECTION_PROBE_RADIANCE:
                case TEX_REFLECTION_PROBE_DISTANCE:
                    return name.contains("Probe") || name.contains("probe");
                case TEX_LIGHTMAP:
                    return name.contains("Lightmap") || name.contains("lightmap");
                case TEX_WIND_FIELD:
                    return name.contains("Wind") || name.contains("wind");
                case TEX_SNOW_DEPTH:
                    return name.contains("SnowDepth") || name.contains("snowDepth");
                case TEX_PRECIPITATION_NOISE:
                    return name.contains("Precipitation") || name.contains("precipitation") ||
                           name.contains("StreakNoise") || name.contains("streakNoise");
                case TEX_WATER_NORMAL_0:
                case TEX_WATER_NORMAL_1:
                    return name.contains("WaterNormal") || name.contains("waterNormal") ||
                           (name.contains("Water") && name.contains("Normal")) ||
                           // The production water shader uses unprefixed names (Water.glsl
                           // binds u_NormalMap0 / u_NormalMap1 to these slots).
                           name == "u_NormalMap0" || name == "u_NormalMap1";
                case TEX_WATER_NOISE:
                    return name.contains("WaterNoise") || name.contains("waterNoise") ||
                           (name.contains("Water") && name.contains("Noise")) ||
                           // Production water shaders bind u_NoiseMap to this slot.
                           name == "u_NoiseMap";
                case TEX_WATER_DEPTH:
                    return name.contains("WaterDepth") || name.contains("waterDepth") ||
                           (name.contains("Scene") && name.contains("Depth"));
                case TEX_WATER_REFRACTION:
                    return name.contains("Refraction") || name.contains("refraction");
                case TEX_WATER_FOAM:
                    return name.contains("Foam") || name.contains("foam");
                case TEX_WATER_DISTURBANCE:
                    return name.contains("Disturbance") || name.contains("disturbance");
                case TEX_WATER_SHORE_DEPTH:
                    // Seabed depth field (issue #1033): the water stages bind
                    // u_ShoreDepth to this slot.
                    return name.contains("Shore") || name.contains("shore");
                case TEX_RAY_TRACED_SHADOW:
                    // Ray-traced shadow visibility mask (issue #1056): the
                    // deferred lighting shaders bind u_RayTracedShadowMask
                    // here.
                    return name.contains("RayTracedShadow") || name.contains("rayTracedShadow");
                case TEX_WATER_SSR:
                    return name.contains("SSR") || name.contains("ssr") ||
                           (name.contains("Screen") && name.contains("Reflection"));
                case TEX_WATER_PLANAR_REFLECTION:
                    return name.contains("PlanarReflection") || name.contains("planarReflection");
                case TEX_WATER_FFT_DISPLACEMENT:
                case TEX_WATER_FFT_DERIVATIVES:
                    // FFT ocean cascade textures: Water.glsl binds
                    // u_FFTDisplacement / u_FFTDerivatives to these slots.
                    return name.contains("FFT") || name.contains("fft") ||
                           name.contains("Displacement") || name.contains("displacement") ||
                           name.contains("Derivatives") || name.contains("derivatives");
                case TEX_GBUFFER_ALBEDO:
                case TEX_GBUFFER_NORMAL:
                case TEX_GBUFFER_EMISSIVE:
                case TEX_GBUFFER_VELOCITY:
                case TEX_GBUFFER_DEPTH:
                case TEX_GBUFFER_BAKEDGI:
                    // Engine convention is `u_G<Attr>` (u_GAlbedo, u_GNormal,
                    // u_GEmissive, u_GVelocity, u_GDepth); some debug shaders also
                    // spell it `GBuffer*`.
                    return name.contains("GBuffer") || name.contains("gBuffer") ||
                           name.contains("gbuffer") ||
                           name == "u_GAlbedo" || name == "u_GNormal" ||
                           name == "u_GEmissive" || name == "u_GVelocity" ||
                           name == "u_GDepth";
                case TEX_OIT_ACCUM:
                case TEX_OIT_REVEALAGE:
                    return name.contains("OIT") || name.contains("oit") ||
                           name.contains("Accum") || name.contains("accum") ||
                           name.contains("Revealage") || name.contains("revealage");
                case TEX_UNDERWATER_WATER_DEPTH:
                    // Dedicated one-off slot (32) for the underwater-fog water-surface
                    // depth; validate its sampler name instead of letting it pass the
                    // generic 10–42 range unchecked. Production: u_WaterSurfaceDepth.
                    return name == "u_WaterSurfaceDepth" ||
                           (name.contains("Water") && name.contains("Surface") && name.contains("Depth"));
                case TEX_FROXEL_FOG:
                    // Integrated froxel fog volume (issue #435): u_FroxelFogVolume.
                    return name.contains("FroxelFog") || name.contains("froxelFog");
                case TEX_FLUID_DEPTH:
                    // Screen-space fluid intermediates (issue #630):
                    // u_FluidDepth / u_FluidThickness.
                    return name.contains("Fluid") || name.contains("fluid");
                case TEX_FLUID_THICKNESS:
                    // And, in the lit shaders, the shade between mountains (issue #2173).
                    return name.contains("Fluid") || name.contains("fluid") || name == "u_MountainShadeMap";
                case TEX_DDGI_IRRADIANCE:
                case TEX_DDGI_VISIBILITY:
                case TEX_DDGI_PROBE_DATA:
                    // Realtime DDGI probe atlases (issue #632):
                    // u_DDGIIrradianceAtlas / u_DDGIVisibilityAtlas / u_DDGIProbeData.
                    return name.contains("DDGI");
                // Volumetric cloudscape inputs (issue #633). Exact names, one
                // per slot — a shared contains("Cloud") would silently accept a
                // shader whose base/detail/weather/shadow bindings are swapped.
                case TEX_CLOUD_BASE_NOISE:
                    return name == "u_CloudBaseNoise";
                case TEX_CLOUD_DETAIL_NOISE:
                    return name == "u_CloudDetailNoise";
                case TEX_CLOUD_WEATHER_MAP:
                    return name == "u_CloudWeatherMap";
                case TEX_CLOUD_SHADOW:
                    return name == "u_CloudShadowMap";
                case TEX_VSM_PHYSICAL:
                    // Virtual Shadow Map physical page pool (issue #702).
                    return name == "u_VSMPhysicalPool";
                case TEX_VOLUMETRIC_SHADOW:
                    // Shared volumetric shadow volume (issue #723).
                    return name == "u_VolumetricShadowVolume";
                case TEX_TERRAIN_VT_INDIRECTION:
                    // Terrain virtual texture (issue #715). Both declared once, in
                    // include/TerrainVirtualTexture.glsl.
                    return name == "u_TerrainVTIndirection";
                case TEX_TERRAIN_VT_CACHE:
                    return name == "u_TerrainVTCache";
                case TEX_RESTIR_DI_RADIANCE:
                    // ReSTIR DI's resolved direct lighting (issue #1140).
                    // Declared once, in include/DeferredLightingShared.glsl.
                    return name == "u_ReSTIRDIRadiance";
                case TEX_RESTIR_GI_RADIANCE:
                    // ReSTIR GI's resolved indirect diffuse (issue #1169).
                    // Declared once, in include/DeferredLightingShared.glsl.
                    return name == "u_ReSTIRGIRadiance";
                case TEX_GROOM_COAT_VOLUME:
                    // The groom coat-shadow volume (issue #1248). Declared once,
                    // in GroomStrand.glsl; include/GroomCoatShadowCommon.glsl
                    // deliberately takes the sampler as a PARAMETER instead of
                    // declaring it, so a shader that includes the helpers is not
                    // forced to bind a volume it does not have.
                    return name == "u_GroomCoatVolume";
                case TEX_SKIN_THICKNESS:
                    // The skin thickness map (issue #1242). Declared by the four
                    // PBR shaders that sample it — PBR_MultiLight{,_Skinned} and
                    // PBR_GBuffer{,_Skinned}.
                    //
                    // AN ARM IS REQUIRED, not optional: the `default` below
                    // accepts 10..42 and >= TEX_SHADER_GRAPH_0, so a new slot
                    // wedged between those two ranges is rejected as
                    // non-standard. That fails
                    // ShaderReflectionBinding.AllProductionShaderBindingsMatchCppLayout
                    // and makes ValidateStandardBindings trace every skin draw.
                    return name == "u_ThicknessMap";
                case TEX_GROOM_COAT_BODY:
                    // The body inside a groom's coat volume (issue #1533).
                    // Declared once, in GroomStrand.glsl, and passed to
                    // include/GroomCoatShadowCommon.glsl as a parameter, as the
                    // coat volume is. Required for the same reason as the arm
                    // above: 77 is outside the default's ranges.
                    return name == "u_GroomCoatBody";
                default:
                    // Accept explicitly defined engine texture slots (TEX_USER_0 through TEX_WATER_SSR, i.e. 10–42)
                    // and shader graph user texture slots (TEX_SHADER_GRAPH_0+)
                    return (binding >= TEX_USER_0 && binding <= TEX_WATER_SSR) ||
                           (binding >= TEX_SHADER_GRAPH_0 && binding < 80);
            }
        }

        // =============================================================================
        // GLSL LAYOUT STRINGS FOR CODE GENERATION
        // =============================================================================

        // Documentation helper: the GLSL block text below mirrors the runtime
        // `UBOStructures::CameraUBO` struct verbatim (including the trailing
        // `u_PrevViewProjection`). Shaders that don't need the prev-frame
        // matrix can still declare a shorter block thanks to std140 trailing-
        // byte tolerance; new shaders should prefer this full layout so
        // motion-vector aware pipelines get the correct member offsets.
        static const char* GetCameraUBOLayout()
        {
            return R"(
layout(std140, binding = 0) uniform CameraMatrices {
    mat4 u_ViewProjection;
    mat4 u_View;
    mat4 u_Projection;
    vec3 u_CameraPosition;
    float _padding0;
    mat4 u_PrevViewProjection;
    vec3 u_RenderOrigin;
    float u_LightingTap;
    mat4 u_ProjectionForReconstruction;
    vec4 u_ScreenSpaceAOParams;
    vec4 u_JitterUV;
};)";
        }

        static std::string GetMultiLightUBOLayout()
        {
            return std::string(R"(
struct LightData {
    vec4 position;         // Position in world space (w = light type)
    vec4 direction;        // Direction for directional/spot lights
    vec4 color;            // Light color and intensity (w = intensity)
    vec4 attenuationParams; // (constant, linear, quadratic, range)
    vec4 spotParams;       // (inner_cutoff, outer_cutoff, falloff, enabled)
};

layout(std140, binding = 5) uniform MultiLightBuffer {
    int u_LightCount;
    int u_MaxLights;
    int u_ShadowCasterCount;
    int u_DirectionalLightCount;
    LightData u_Lights[)") +
                   std::to_string(UBOStructures::MultiLightUBO::MAX_LIGHTS) + R"(];
};)";
        }

        static const char* GetPBRMaterialUBOLayout()
        {
            return R"(
layout(std140, binding = 2) uniform PBRMaterialProperties {
    vec4 u_BaseColorFactor;
    vec4 u_EmissiveFactor;
    float u_MetallicFactor;
    float u_RoughnessFactor;
    float u_NormalScale;
    float u_OcclusionStrength;
    int u_UseAlbedoMap;
    int u_UseNormalMap;
    int u_UseMetallicRoughnessMap;
    int u_UseAOMap;
    int u_UseEmissiveMap;
    int u_EnableIBL;
    int u_ApplyGammaCorrection;
    float u_AlphaCutoff;
    int u_EnableLightProbes;
    float u_IBLIntensity;
    int u_AlphaMode;
    int u_WetSurface;
    float u_TransmissionFactor;
    float u_IOR;
    float u_ThicknessFactor;
    float u_AttenuationSigmaR;
    float u_AttenuationSigmaG;
    float u_AttenuationSigmaB;
    float _pbrMaterialPad0;
    float _pbrMaterialPad1;
};)";
        }

        static std::string GetAnimationUBOLayout()
        {
            // Compile-time validation that GLSL array size matches C++ constant
            constexpr u32 glsl_max_bones = UBOStructures::AnimationConstants::MAX_BONES;
            static_assert(glsl_max_bones == UBOStructures::AnimationUBO::MAX_BONES,
                          "GLSL MAX_BONES must match C++ AnimationUBO::MAX_BONES");

            return std::string(R"(
layout(std140, binding = 4) uniform AnimationMatrices {
    mat4 u_BoneMatrices[)") +
                   std::to_string(glsl_max_bones) + R"(];
};)";
        }

        // Compile-time validation for shader constant consistency
        static_assert(UBOStructures::AnimationUBO::MAX_BONES == UBOStructures::AnimationConstants::MAX_BONES,
                      "Animation shader constants must be consistent across UBO structures");

        static const char* GetStandardTextureBindings()
        {
            return R"(
layout(binding = 0) uniform sampler2D u_DiffuseMap;
layout(binding = 1) uniform sampler2D u_SpecularMap;
layout(binding = 2) uniform sampler2D u_NormalMap;
layout(binding = 3) uniform sampler2D u_HeightMap;
layout(binding = 4) uniform sampler2D u_AmbientMap;
layout(binding = 5) uniform sampler2D u_EmissiveMap;
layout(binding = 6) uniform sampler2D u_RoughnessMap;
layout(binding = 7) uniform sampler2D u_MetallicMap;)";
        }

        static const char* GetPBRTextureBindings()
        {
            return R"(
layout(binding = 0) uniform sampler2D u_AlbedoMap;
layout(binding = 1) uniform sampler2D u_MetallicRoughnessMap;
layout(binding = 2) uniform sampler2D u_NormalMap;
layout(binding = 4) uniform sampler2D u_AOMap;
layout(binding = 5) uniform sampler2D u_EmissiveMap;
layout(binding = 9) uniform samplerCube u_EnvironmentMap;
layout(binding = 10) uniform samplerCube u_IrradianceMap;
layout(binding = 11) uniform samplerCube u_PrefilterMap;
layout(binding = 12) uniform sampler2D u_BRDFLutMap;)";
        }

        static std::string GetShadowUBOLayout()
        {
            // The atlas array sizes come from the C++ struct constant so this
            // GLSL reference block can never silently drift from ShadowUBO.
            static const std::string s_Layout =
                std::string(R"(
layout(std140, binding = 6) uniform ShadowData {
    mat4 u_DirectionalLightSpaceMatrices[4];
    vec4 u_CascadePlaneDistances;
    vec4 u_ShadowParams;  // x=csmDepthBiasTexels, y=normalBias (m), z=softness, w=maxShadowDistance
    mat4 u_AtlasEntryMatrices[)") +
                std::to_string(UBOStructures::ShadowUBO::MAX_SHADOW_ATLAS_ENTRIES) +
                R"(];    // light VP per shadow-atlas entry (spot = 1 entry, point = 6 face entries)
    vec4 u_AtlasEntryScaleOffset[)" +
                std::to_string(UBOStructures::ShadowUBO::MAX_SHADOW_ATLAS_ENTRIES) +
                R"(]; // xy = UV scale, zw = UV offset of the entry's atlas tile
    int u_DirectionalShadowEnabled;
    int u_AtlasEntryCount;
    int u_ShadowMapResolution;
    int u_AtlasResolution;
    int u_CascadeDebugEnabled;
    int u_SoftShadowMode;  // 0 = legacy hardware PCF, 1 = PCSS (contact-hardening)
    float u_AtlasDepthBiasTexels; // local-light atlas depth bias, in TEXELS of the entry's tile (#1533)
    float u_ShadowNormalBiasTexels; // cascades' normal offset, in TEXELS of the cascade sampled (#2215)
    ivec4 u_RayTracedShadowLightIndices; // light index per mask channel, -1 = unassigned (#1056)
    vec4 u_RayTracedShadowParams;        // x = mask active, yzw reserved (#1056)
};)";
            return s_Layout;
        }

        static const char* GetDecalUBOLayout()
        {
            return R"(
layout(std140, binding = 21) uniform DecalData {
    mat4 u_InverseDecalTransform;
    mat4 u_InverseViewProjection;
    vec4 u_DecalColor;
    vec4 u_DecalParams; // x = fadeDistance, y = normalAngleThreshold, z = receiver query, w = class pattern spacing
};)";
        }

        static const char* GetForwardPlusUBOLayout()
        {
            return R"(
layout(std140, binding = 25) uniform ForwardPlusParams {
    uvec4 fplus_Params;       // x = ClusterCountX, y = ClusterCountY, z = Enabled (0/1), w = ClusterCountZ
    vec4  fplus_TileScale;    // xy = clusterCount / screenSize, zw = exact screen extent
    vec4  fplus_DepthSlicing; // x = sliceScale, y = sliceBias, z = zNear, w = zFar
};)";
        }

        // Per-instance data SSBO indexed by gl_InstanceIndex. Layout mirrors
        // OloEngine::InstanceData (Renderer/Instancing/InstanceData.h, 272 B
        // std430). Shaders migrating from the legacy ModelUBO (binding = 3)
        // replace `u_Model` with `instances[gl_InstanceIndex].Transform`,
        // `u_Normal` with `instances[gl_InstanceIndex].Normal`, etc. Non-
        // instanced draws bind a single-element instance buffer so the same
        // shader body works in both cases. Shader source generated in C++ (the
        // magenta fallback, ShaderGraph output) splices this block in too: every
        // draw binds it, so a vertex stage reads instances[gl_InstanceIndex].
        static const char* GetInstanceSSBOLayout()
        {
            return R"(
struct InstanceData {
    mat4 Transform;
    mat4 Normal;
    mat4 PrevTransform;
    vec4 Color;
    int  EntityID;
    float Custom;
    uvec2 StableID;
    vec4 LightmapScaleOffset;
    uvec4 GPUSceneRef;
    uvec4 CrowdPose;
};

layout(std430, binding = 15) readonly buffer InstanceBuffer {
    InstanceData instances[];
};)";
        }
    };
} // namespace OloEngine
