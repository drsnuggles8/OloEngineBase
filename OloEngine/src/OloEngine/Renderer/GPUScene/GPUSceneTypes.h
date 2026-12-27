#pragma once

#include "OloEngine/Renderer/SkinProfile.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Renderer/LightCommon.h"
#include "OloEngine/Renderer/RHI/RHITypes.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <compare>
#include <cstddef>
#include <limits>
#include <type_traits>
#include <utility>

// The canonical GPU Scene record contract (issues #991, #992, #993).
//
// Every record kind below follows one identity rule set, and the rule set is
// what the L1 property tests pin:
//
//   * A record is addressed by a stable KEY. The key never changes for the
//     lifetime of the authored thing (an entity's light of one type, one
//     imported material of one mesh source, the published global environment).
//   * The registry allocates a SLOT per key: reuse the slot the key already
//     owns, else the lowest free slot, else append. Commit order is key order,
//     so registry iteration order cannot move a slot.
//   * A slot carries a GENERATION. Zero is invalid. A handle is (slot,
//     generation); a consumer that stores a handle across frames re-validates
//     it against the record's Generation field.
//   * A COMPATIBLE edit keeps the generation and only dirties the record:
//     movement, colour, intensity, range, cone, factors, flags that do not
//     change how the surface or light is classified.
//   * An INCOMPATIBLE edit advances the generation in place so temporal
//     consumers reject their history for that slot: a material's closure
//     version, material type, alpha mode or any texture swap; an environment
//     texture swap; a light type change (the type is part of the key, so it
//     retires the old slot and allocates a new one). Removal always advances
//     the generation, and the slot is retired for RetirementFrameCount frames
//     before it can be reused, so a buffered frame never reads a recycled slot.
//     A slot whose generation would wrap to zero is never reused and keeps
//     its last generation on the tombstone, so a consumer tests the record's
//     Active flag as well as the generation it holds.
//   * An owner-token change (scene reload, backend switch) resets every kind
//     at once. Live slots are tombstoned and retired, or for a GPU-backed
//     Vulkan instance table the entire version retires and a new table
//     starts above all prior generations (#2041). Every texture heap offset
//     is dropped with the record, and the next extraction re-resolves.
//
// Parity with GLSL is pinned twice: the static_assert blocks below (mechanism
// A) and the SPIRV-Cross reflection test over include/GPUScene.glsl
// (mechanism B, GPUSceneLayoutTest.cpp). Change a record on one side only and
// the other side fails loudly.
namespace OloEngine
{
    struct GPUSceneHandle
    {
        static constexpr u32 InvalidIndex = std::numeric_limits<u32>::max();

        u32 m_Index = InvalidIndex;
        u32 m_Generation = 0;

        [[nodiscard]] constexpr bool IsValid() const
        {
            return m_Index != InvalidIndex && m_Generation != 0;
        }

        [[nodiscard]] auto operator==(const GPUSceneHandle&) const -> bool = default;
    };

    struct GPUSceneAllocationPolicy
    {
        // GPU Scene is committed once per view/frame. A removed slot cannot be
        // recycled until the frame-resource slot that could still reference it
        // has completed on the GPU.
        static constexpr u64 RetirementFrameCount = 2;

        [[nodiscard]] static constexpr u64 RetirementReadyFrame(u64 currentFrame)
        {
            constexpr u64 maxFrame = std::numeric_limits<u64>::max();
            return currentFrame > maxFrame - RetirementFrameCount
                       ? maxFrame
                       : currentFrame + RetirementFrameCount;
        }

        // Zero is the invalid generation. Returning it permanently retires a
        // max-generation slot instead of wrapping an ancient handle alive.
        [[nodiscard]] static constexpr u32 NextGeneration(u32 current)
        {
            return current == std::numeric_limits<u32>::max() ? 0u : current + 1u;
        }

        [[nodiscard]] static constexpr u32 GrowCapacity(u32 current, u32 required)
        {
            u32 capacity = std::max(current, 1u);
            while (capacity < required)
            {
                if (capacity > std::numeric_limits<u32>::max() / 2u)
                {
                    return required;
                }
                capacity *= 2u;
            }
            return capacity;
        }
    };

    // A descriptor-heap offset that no consumer may index with. The material
    // and environment records carry the RHI resource handle (index +
    // generation) of every texture AND the heap offset that resolves it. The
    // offset is whatever HeapBinding::ResolveRecordTextureOffset returned at
    // extraction: a live heap slot on Vulkan (and on GL with the bindless heap
    // enabled), or this value when the heap is not enabled. A consumer that
    // finds this value must bind through the slot path; it must never treat
    // the record as a bindless promise (#805 is not assumed here).
    inline constexpr u32 GPUSceneHeapOffsetUnresolved = RHI::HeapOffset::Invalid;

    enum GPUSceneInstanceFlag : u32
    {
        GPUSceneInstanceFlagActive = 1u << 0,
        // The instance is an ANIMATED surface (issue #1228): its vertex buffer
        // holds a rest/morphed surface that a bone palette deforms in the
        // vertex stage, and its DeformationRevision lanes are meaningful.
        // Without this bit a consumer cannot tell a rigid instance — whose
        // revisions are legitimately 0 and 0 — from an animated one whose
        // history was just thrown away, and those are opposite verdicts:
        // "no motion because it is rigid" versus "no velocity available".
        GPUSceneInstanceFlagAnimated = 1u << 1,
        // A parent record owns motion but has no surface. Geometry consumers
        // walk the children or their tracing proxies, never this slot.
        GPUSceneInstanceFlagTransformOnly = 1u << 2,
    };

    enum GPUSceneGeometryFlag : u32
    {
        GPUSceneGeometryFlagActive = 1u << 0,
        // This record's vertex stream is a DEFORMED one (issue #1229): a
        // per-surface buffer written by skinning, a CPU morph overlay, or
        // another deformation producer. A CPU overlay needs refits even when
        // the instance has no animated bone palette.
        //
        // It is a GEOMETRY flag rather than an instance flag because it
        // describes the stream, and because that is the level the consumer asks
        // at: RayTracingScene classifies per instance but decides BUILDS per
        // geometry, and "does this BLAS have to refit every frame" is a
        // question about the geometry.
        //
        // A record carrying it is inherently unshared — a deformed stream
        // belongs to exactly one entity — which is what gives an animated
        // surface its own BLAS without a second key space. Two characters
        // sharing a skinned mesh share the REST buffer and therefore used to
        // share a geometry record; they hold different poses and must not.
        GPUSceneGeometryFlagDeformed = 1u << 1,
        // Bounded canonical vegetation groups produced before the AS build.
        // The device builder applies the separate vegetation AS-memory budget.
        GPUSceneGeometryFlagVegetation = 1u << 2,
        // A groom's ray-space proxy (issue #1253): the coat's strands as
        // world-space crossed ribbons, built by the CPU before the AS build.
        // Its own flag rather than Vegetation's, because the device builder
        // applies a SEPARATE AS-memory budget to each — a scene with both would
        // otherwise let a forest's canopy evict an animal's coat from the
        // ray-traced world, or the reverse, with no counter able to say which.
        GPUSceneGeometryFlagGroom = 1u << 3,
        // Source topology for raster draws. A separate triangle proxy, when
        // available, is the only representation offered to the AS builder.
        GPUSceneGeometryFlagVirtualTriangles = 1u << 4,
        GPUSceneGeometryFlagCurves = 1u << 5,
    };

    // Mirrors Material's authored state one bit per knob, so the deferred
    // G-Buffer flags lane, the closure contract and the shadow filter can all
    // read the same word. TwoSided / Blend / DepthTest / DisableShadowCasting
    // mirror MaterialFlag; IBL mirrors Material::IsIBLEnabled (the material's
    // own opt-in, not the runtime global); the *Map bits mirror
    // PBRMaterialUBO's Use*Map ints and are set exactly when the matching
    // texture handle is valid. Bits 1, 7 and 13 were the Phong material's
    // PBR / UseTextureMaps / SpecularMap bits (#1499) and are unassigned.
    enum GPUSceneMaterialFlag : u32
    {
        GPUSceneMaterialFlagActive = 1u << 0,
        GPUSceneMaterialFlagTwoSided = 1u << 2,
        GPUSceneMaterialFlagBlend = 1u << 3,
        GPUSceneMaterialFlagDepthTest = 1u << 4,
        GPUSceneMaterialFlagDisableShadowCasting = 1u << 5,
        GPUSceneMaterialFlagIBL = 1u << 6,
        GPUSceneMaterialFlagStonyInRain = 1u << 7, // WetSurface::Stony
        GPUSceneMaterialFlagAlbedoMap = 1u << 8,
        GPUSceneMaterialFlagMetallicRoughnessMap = 1u << 9,
        GPUSceneMaterialFlagNormalMap = 1u << 10,
        GPUSceneMaterialFlagOcclusionMap = 1u << 11,
        GPUSceneMaterialFlagEmissiveMap = 1u << 12,
        GPUSceneMaterialFlagSoaksRain = 1u << 13,    // WetSurface::Soaking
        GPUSceneMaterialFlagTransmission = 1u << 14, // authored transport unsupported by the restricted PT tier
        // The map has ONE mip level, so a raster draw samples it isotropically
        // (issue #2168). In the order of the *Map bits above, seven higher:
        // include/MaterialShaderHeapTable.glsl shifts them out together.
        GPUSceneMaterialFlagAlbedoSingleLevel = 1u << 15,
        GPUSceneMaterialFlagMetallicRoughnessSingleLevel = 1u << 16,
        GPUSceneMaterialFlagNormalSingleLevel = 1u << 17,
        GPUSceneMaterialFlagOcclusionSingleLevel = 1u << 18,
        GPUSceneMaterialFlagEmissiveSingleLevel = 1u << 19,
    };

    enum GPUSceneLightFlag : u32
    {
        GPUSceneLightFlagActive = 1u << 0,
        GPUSceneLightFlagCastShadows = 1u << 1,
    };

    enum GPUSceneEnvironmentFlag : u32
    {
        GPUSceneEnvironmentFlagActive = 1u << 0,
        // Irradiance, prefilter and BRDF LUT are all valid (EnvironmentMap::HasIBL).
        GPUSceneEnvironmentFlagIBL = 1u << 1,
        // The radiance cubemap itself is valid (skybox / specular source).
        GPUSceneEnvironmentFlagEnvironmentMap = 1u << 2,
    };

    // Numbering matches PBRCommon.glsl's DIRECTIONAL_LIGHT / POINT_LIGHT /
    // SPOT_LIGHT / SPHERE_AREA_LIGHT and MultiLightData's type tags, so the
    // raster adapter is a copy, never a remap.
    enum class GPUSceneLightType : u32
    {
        Directional = 0,
        Point = 1,
        Spot = 2,
        SphereArea = 3,
    };

    // Which authored thing a material key names. The owner/slot pair is
    // interpreted per source.
    enum class GPUSceneMaterialSource : u32
    {
        // The engine default material. Owner and slot are 0.
        Default = 0,
        // A MeshSource's imported material: owner is the mesh source's vertex
        // buffer identity (RHI::HashKey, the same identity the geometry key
        // uses), slot is Submesh::m_MaterialIndex.
        Imported = 1,
        // A MaterialComponent / InstancedMeshComponent override: owner is the
        // stable entity id, slot is the override lane
        // (GPUSceneMaterialOverrideLane), so an entity carrying both keeps two
        // records. Two entities with byte-identical overrides are two records
        // on purpose: the authored data is per entity.
        EntityOverride = 2,
        // A key that names no record: an imported material on a mesh source
        // with neither an asset handle nor GPU buffers. The renderer skips
        // extraction for it, and ExtractGPUSceneMesh rejects the same source,
        // so nothing can reference it.
        Unresolvable = 3,
        // Private foliage geometry buffer + draw part. Shared across spatial
        // groups of a layer, separate from imported and entity material keys.
        Foliage = 4,
        // A groom's ray-space proxy material (issue #1253): owner is the
        // groom entity's stable id, slot is 0. Its own source because a coat's
        // proxy material is derived from the fibre material rather than
        // imported or authored on the entity, and a key space it shared with
        // either could collide with a real material on the same entity.
        Groom = 5,
        // An entity's PATCHED copy of one imported material
        // (MaterialOverridesComponent, issue #1533): owner is the stable entity
        // id, slot is the imported material's index in the table the submesh
        // resolves against (Submesh::m_MaterialIndex, or the Model's slot). Its
        // own source because the copy is per entity — the shared Imported record
        // of the same slot keeps shading every other entity using the mesh — and
        // an EntityOverride key would collapse every patched slot of the entity
        // into one record.
        EntityPatch = 6,
    };

    // Which component supplied an EntityOverride material; it is the key's
    // slot because one entity can carry both at once.
    enum class GPUSceneMaterialOverrideLane : u32
    {
        MaterialComponent = 0,
        InstancedMesh = 1,
    };

    enum class GPUSceneVertexFormat : u32
    {
        Unknown = 0,
        OloVertex = 1,
        LinearCurve = 2,
        BSplineCurve = 3,
    };

    enum class GPUSceneIndexFormat : u32
    {
        Unknown = 0,
        UInt32 = 1,
    };

    // Three affine rows avoid uploading the invariant fourth matrix row. The
    // representation is intentionally shared with the std430 shader contract.
    struct alignas(16) GPUSceneTransform
    {
        glm::vec4 Row0{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4 Row1{ 0.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4 Row2{ 0.0f, 0.0f, 1.0f, 0.0f };
    };

    struct alignas(16) GPUSceneInstance
    {
        GPUSceneTransform CurrentTransform;
        GPUSceneTransform PreviousTransform;

        u32 GeometryIndex = GPUSceneHandle::InvalidIndex;
        u32 GeometryGeneration = 0;
        // The canonical material slot (GPUSceneMaterial), never a mesh-local
        // material index. MaterialGeneration is the slot generation at commit
        // time; a consumer compares it with the material record's Generation
        // to reject history across an incompatible material edit.
        u32 MaterialIndex = GPUSceneHandle::InvalidIndex;
        u32 StableIndex = GPUSceneHandle::InvalidIndex;

        u32 VisibilityMask = 0;
        u32 Flags = 0;
        u32 Generation = 0;
        u32 MaterialGeneration = 0;

        // Issue #1228 — the deformation half of this instance's identity.
        //
        // These two are copied VERBATIM from the input; they deliberately do
        // NOT use the slot-derived rule PreviousTransform uses
        // (`slot.m_Live ? last frame's value : this frame's`). The two answer
        // different questions and the difference is not cosmetic:
        //
        //   * the transform's previous value is "where this RECORD was last
        //     frame", so an instance that was not extracted last frame
        //     correctly starts static;
        //   * the deformation's previous value is "which pose the PALETTE the
        //     shaders will read was measured against". SkeletalDeformationSystem
        //     advances every skinned entity every frame whether or not it was
        //     drawn, so a surface that was culled for a frame still has a
        //     genuine, continuous bone history — and the slot-derived rule
        //     would also be blind to a reset that lands AFTER this frame's
        //     advance (a morph surface that moved, an LOD switch), which is
        //     exactly the case the revision exists to catch.
        //
        // Continuity is `DeformationRevision == PreviousDeformationRevision + 1`
        // in u32 modular arithmetic; equal values mean the history was dropped.
        // Both are 0 on a rigid instance, which is why a consumer must test
        // GPUSceneInstanceFlagAnimated before reading them.
        u32 DeformationRevision = 0;
        u32 PreviousDeformationRevision = 0;
        // Animation::DeformationHistoryResetCause, widened to u32 for the
        // std430 mirror. The record carries the REASON as well as the fact so a
        // debug view and olo_gpu_scene diagnostics can name it without
        // re-deriving it from CPU state they cannot see.
        u32 DeformationResetCause = 0;
        // How many times this surface's DEFORMED VERTEX STREAM has actually
        // been rewritten (issue #1229). Zero without a deformed stream.
        // CPU morphs advance this independently of bone history (#2126).
        //
        // This lane was `DeformationPad0`, so it costs no bytes and moves no
        // offset — the std430 mirror declared the same padding word.
        //
        // It is NOT DeformationRevision, and the difference is the whole reason
        // it exists. That counter advances once per frame for every skinned
        // entity whether or not it animated (#1226's frame-boundary rule), so
        // it ticks for a character standing perfectly still. A consumer that
        // caches something built FROM these vertices — an acceleration
        // structure — has to know whether the vertices moved, not whether a
        // frame elapsed, and only the producer can answer that.
        u32 DeformedContentRevision = 0;

        // rgb = the tint this instance multiplies into its material's base
        // colour (issue #1691); a is reserved and always 1. The instance, not
        // the material, owns it: N instances of an InstancedMeshComponent share
        // one material record and differ only here, and a ray that hits one has
        // nothing else to tell them apart by. Raster reads the same value from
        // InstanceData::Color, so a hybrid frame and a raster frame agree on
        // instanced geometry. (1, 1, 1) on every instance that authored no
        // tint, and a multiply by it is exact.
        glm::vec4 Tint{ 1.0f };
    };

    struct alignas(16) GPUSceneGeometry
    {
        u32 VertexBufferIndex = RHI::ResourceHandle::InvalidIndex;
        u32 VertexBufferGeneration = 0;
        u32 IndexBufferIndex = RHI::ResourceHandle::InvalidIndex;
        u32 IndexBufferGeneration = 0;

        u64 VertexAddress = 0;
        u64 IndexAddress = 0;

        u32 VertexFormat = 0;
        u32 IndexFormat = 0;
        u32 FirstIndex = 0;
        u32 IndexCount = 0;

        i32 BaseVertex = 0;
        u32 VertexCount = 0;
        u32 Generation = 0;
        u32 Flags = 0;
    };

    // The canonical material record (issue #992). Field inventory is
    // PBRMaterialUBO, and every UBO field is either carried or named here as
    // deliberately excluded:
    //
    //   carried  BaseColorFactor, EmissiveFactor,
    //            Metallic/Roughness/NormalScale/OcclusionStrength, AlphaCutoff,
    //            AlphaMode, the Use*Map /
    //            DoubleSided / AlphaMode switches (Flags), and every
    //            material-owned texture as RHI handle + heap offset.
    //   excluded EnableIBL's runtime half, IBLIntensity, ApplyGammaCorrection
    //            and EnableLightProbes are pass state set by the renderer per
    //            draw, not material data; the material's own IBL opt-in is
    //            GPUSceneMaterialFlagIBL. The IBL texture trio and the
    //            environment cubemap are environment data and live in
    //            GPUSceneEnvironment: PBRMaterialUBO::HeapOffsets[1..2] are
    //            populated from the global IBL fallback today, and giving
    //            them a material home would duplicate that record per material.
    struct alignas(16) GPUSceneMaterial
    {
        glm::vec4 BaseColorFactor{ 0.0f };
        glm::vec4 EmissiveFactor{ 0.0f };

        f32 MetallicFactor = 0.0f;
        f32 RoughnessFactor = 0.0f;
        f32 NormalScale = 0.0f;
        f32 OcclusionStrength = 0.0f;

        f32 AlphaCutoff = 0.0f;
        u32 AlphaMode = 0;
        u32 PadClosure = 0;
        u32 Flags = 0;

        u32 AlbedoTextureIndex = RHI::ResourceHandle::InvalidIndex;
        u32 AlbedoTextureGeneration = 0;
        u32 MetallicRoughnessTextureIndex = RHI::ResourceHandle::InvalidIndex;
        u32 MetallicRoughnessTextureGeneration = 0;

        u32 NormalTextureIndex = RHI::ResourceHandle::InvalidIndex;
        u32 NormalTextureGeneration = 0;
        u32 OcclusionTextureIndex = RHI::ResourceHandle::InvalidIndex;
        u32 OcclusionTextureGeneration = 0;

        u32 EmissiveTextureIndex = RHI::ResourceHandle::InvalidIndex;
        u32 EmissiveTextureGeneration = 0;
        u32 AlbedoHeapOffset = GPUSceneHeapOffsetUnresolved;
        u32 MetallicRoughnessHeapOffset = GPUSceneHeapOffsetUnresolved;

        u32 NormalHeapOffset = GPUSceneHeapOffsetUnresolved;
        u32 OcclusionHeapOffset = GPUSceneHeapOffsetUnresolved;
        u32 EmissiveHeapOffset = GPUSceneHeapOffsetUnresolved;
        u32 StableIndex = GPUSceneHandle::InvalidIndex;

        u32 Generation = 0;
        // PBR_GBuffer.glsl reads kind and profile
        // from the PER-INSTANCE record when one is linked, so an instanced batch
        // can cover several materials in one draw. Left in the per-draw UBO
        // alone, every instance in such a batch would have been tagged with
        // whichever material's kind and profile the UBO happened to hold, and on
        // the deferred path that is a head shading as a generic dielectric — or
        // a rock wearing someone's skin profile — with nothing to see in a log.
        u32 MaterialKind = 0;
        u32 SkinProfileSlot = kSkinProfileSlotNone;
        // A real member on both sides rather than implicit padding, so the struct
        // and its std430 twin in GPUScene.glsl end on the same 16-byte boundary.
        u32 Pad0 = 0;
    };

    // The canonical analytic light record (issue #993). Field inventory is the
    // four light components, and every authored field is carried or named:
    //
    //   carried  position (render-relative, see below), direction (as authored;
    //            a spot direction passes through SanitizeSpotLightDirection and
    //            is NOT normalised, exactly like the raster packing), colour,
    //            intensity (the authored unitless multiplier every evaluator
    //            reads today), range, sphere radius, inner/outer cone as the
    //            cosines every evaluator consumes, the quadratic attenuation
    //            coefficient exactly as authored, the spot falloff exponent
    //            (1.0, the value PBRCommon's calculateSpotIntensity is fed) and
    //            CastShadows.
    //   excluded the shadow atlas / VSM layer base entry is a per-frame render
    //            allocation, not authored data; the adapter emits "none" and
    //            Scene patches the raster structs after allocation as before.
    //            DirectionalLightComponent's bias / normal bias / max distance /
    //            cascade lambda / cascade debug are CSM configuration consumed
    //            through ShadowMap::SetSettings, not photometry. Point / spot
    //            m_ShadowBias / m_ShadowNormalBias are authored but read by no
    //            GPU path today (pre-existing); they are excluded rather than
    //            given a lane nothing consumes.
    //
    // Position is render-relative (camera-relative-rendering.md: a bare light
    // position uploaded to the GPU is shifted by the render origin), matching
    // GPUSceneInstance's transforms so one consumer reads one space.
    struct alignas(16) GPUSceneLight
    {
        // xyz = position (0 for directional), w = range (0 for directional).
        glm::vec4 PositionAndRange{ 0.0f };
        // xyz = direction the light travels, w = emitter sphere radius
        // (sphere area lights only, else 0).
        glm::vec4 DirectionAndRadius{ 0.0f };
        // rgb = colour, w = intensity.
        glm::vec4 ColorAndIntensity{ 0.0f };
        // x = cos(inner cutoff), y = cos(outer cutoff), z = quadratic
        // attenuation coefficient, w = spot falloff exponent.
        glm::vec4 ShapeParams{ 0.0f };

        u32 Type = 0;
        u32 Flags = 0;
        u32 StableIndex = GPUSceneHandle::InvalidIndex;
        u32 Generation = 0;
    };

    // The environment record's home (issue #993): one slot per published
    // environment, carrying the texture identities and the intensity. Slot 0
    // mirrors Renderer3D's global IBL as published by SetGlobalIBL /
    // OverrideGlobalIrradiance. Sampling distributions are deliberately not
    // here; a future emissive/environment distribution record references this
    // slot by (StableIndex, Generation).
    struct alignas(16) GPUSceneEnvironment
    {
        u32 EnvironmentIndex = RHI::ResourceHandle::InvalidIndex;
        u32 EnvironmentGeneration = 0;
        u32 IrradianceIndex = RHI::ResourceHandle::InvalidIndex;
        u32 IrradianceGeneration = 0;

        u32 PrefilterIndex = RHI::ResourceHandle::InvalidIndex;
        u32 PrefilterGeneration = 0;
        u32 BRDFLutIndex = RHI::ResourceHandle::InvalidIndex;
        u32 BRDFLutGeneration = 0;

        u32 EnvironmentHeapOffset = GPUSceneHeapOffsetUnresolved;
        u32 IrradianceHeapOffset = GPUSceneHeapOffsetUnresolved;
        u32 PrefilterHeapOffset = GPUSceneHeapOffsetUnresolved;
        u32 BRDFLutHeapOffset = GPUSceneHeapOffsetUnresolved;

        f32 Intensity = 0.0f;
        u32 Flags = 0;
        u32 StableIndex = GPUSceneHandle::InvalidIndex;
        u32 Generation = 0;
    };

    // Parity mechanism A: the std430 contract of every record, pinned here and
    // again by reflection in GPUSceneLayoutTest.cpp.
    static_assert(sizeof(GPUSceneTransform) == 48);
    static_assert(alignof(GPUSceneTransform) == 16);
    static_assert(sizeof(GPUSceneInstance) == 160);
    static_assert(alignof(GPUSceneInstance) == 16);
    static_assert(std::is_standard_layout_v<GPUSceneInstance>);
    static_assert(std::is_trivially_copyable_v<GPUSceneInstance>);
    static_assert(offsetof(GPUSceneInstance, CurrentTransform) == 0);
    static_assert(offsetof(GPUSceneInstance, PreviousTransform) == 48);
    static_assert(offsetof(GPUSceneInstance, GeometryIndex) == 96);
    static_assert(offsetof(GPUSceneInstance, VisibilityMask) == 112);
    static_assert(offsetof(GPUSceneInstance, MaterialGeneration) == 124);
    static_assert(offsetof(GPUSceneInstance, DeformationRevision) == 128);
    static_assert(offsetof(GPUSceneInstance, PreviousDeformationRevision) == 132);
    static_assert(offsetof(GPUSceneInstance, DeformationResetCause) == 136);
    static_assert(offsetof(GPUSceneInstance, DeformedContentRevision) == 140);
    static_assert(offsetof(GPUSceneInstance, Tint) == 144);
    static_assert(sizeof(GPUSceneGeometry) == 64);
    static_assert(alignof(GPUSceneGeometry) == 16);
    static_assert(std::is_standard_layout_v<GPUSceneGeometry>);
    static_assert(std::is_trivially_copyable_v<GPUSceneGeometry>);
    static_assert(offsetof(GPUSceneGeometry, VertexAddress) == 16);
    static_assert(offsetof(GPUSceneGeometry, VertexFormat) == 32);
    static_assert(offsetof(GPUSceneGeometry, BaseVertex) == 48);
    static_assert(offsetof(GPUSceneGeometry, Generation) == 56);
    static_assert(sizeof(GPUSceneMaterial) == 144);
    static_assert(alignof(GPUSceneMaterial) == 16);
    static_assert(std::is_standard_layout_v<GPUSceneMaterial>);
    static_assert(std::is_trivially_copyable_v<GPUSceneMaterial>);
    static_assert(offsetof(GPUSceneMaterial, BaseColorFactor) == 0);
    static_assert(offsetof(GPUSceneMaterial, EmissiveFactor) == 16);
    static_assert(offsetof(GPUSceneMaterial, MetallicFactor) == 32);
    static_assert(offsetof(GPUSceneMaterial, AlphaCutoff) == 48);
    static_assert(offsetof(GPUSceneMaterial, PadClosure) == 56);
    static_assert(offsetof(GPUSceneMaterial, AlbedoTextureIndex) == 64);
    static_assert(offsetof(GPUSceneMaterial, NormalTextureIndex) == 80);
    static_assert(offsetof(GPUSceneMaterial, EmissiveTextureIndex) == 96);
    static_assert(offsetof(GPUSceneMaterial, AlbedoHeapOffset) == 104);
    static_assert(offsetof(GPUSceneMaterial, NormalHeapOffset) == 112);
    static_assert(offsetof(GPUSceneMaterial, EmissiveHeapOffset) == 120);
    static_assert(offsetof(GPUSceneMaterial, StableIndex) == 124);
    static_assert(offsetof(GPUSceneMaterial, Generation) == 128);
    static_assert(offsetof(GPUSceneMaterial, MaterialKind) == 132);
    static_assert(offsetof(GPUSceneMaterial, SkinProfileSlot) == 136);
    static_assert(sizeof(GPUSceneLight) == 80);
    static_assert(alignof(GPUSceneLight) == 16);
    static_assert(std::is_standard_layout_v<GPUSceneLight>);
    static_assert(std::is_trivially_copyable_v<GPUSceneLight>);
    static_assert(offsetof(GPUSceneLight, PositionAndRange) == 0);
    static_assert(offsetof(GPUSceneLight, DirectionAndRadius) == 16);
    static_assert(offsetof(GPUSceneLight, ColorAndIntensity) == 32);
    static_assert(offsetof(GPUSceneLight, ShapeParams) == 48);
    static_assert(offsetof(GPUSceneLight, Type) == 64);
    static_assert(offsetof(GPUSceneLight, Generation) == 76);
    static_assert(sizeof(GPUSceneEnvironment) == 64);
    static_assert(alignof(GPUSceneEnvironment) == 16);
    static_assert(std::is_standard_layout_v<GPUSceneEnvironment>);
    static_assert(std::is_trivially_copyable_v<GPUSceneEnvironment>);
    static_assert(offsetof(GPUSceneEnvironment, EnvironmentIndex) == 0);
    static_assert(offsetof(GPUSceneEnvironment, PrefilterIndex) == 16);
    static_assert(offsetof(GPUSceneEnvironment, EnvironmentHeapOffset) == 32);
    static_assert(offsetof(GPUSceneEnvironment, Intensity) == 48);
    static_assert(offsetof(GPUSceneEnvironment, Generation) == 60);

    struct GPUSceneDirtyRange
    {
        u32 m_FirstIndex = 0;
        u32 m_Count = 0;

        [[nodiscard]] auto operator==(const GPUSceneDirtyRange&) const -> bool = default;
    };

    enum class GPUSceneUnsupportedCategory : u32
    {
        Virtualized = 0,
        SoftwareRaster,
        Procedural,
        Terrain,
        Foliage,
        Particles,
        Fluids,
        Skinned,
        LegacyModel,
        Tiles,
        Cloth,
        // Groom submissions without usable curve topology.
        Groom,
        // Renderable geometry that was OFFERED to the canonical scene and
        // produced no instance (issue #1065): no vertex array, no GPU buffers,
        // a submesh index the source does not hold. Reported by
        // Renderer3D::ExtractGPUSceneMesh itself rather than by each caller, so
        // a path that starts extracting cannot forget to count its own
        // rejections. The categories above name geometry a path knows in
        // advance it cannot represent; this one names geometry that was tried.
        NotExtractable,
        Count,
    };

    static constexpr sizet GPUSceneUnsupportedCategoryCount =
        static_cast<sizet>(GPUSceneUnsupportedCategory::Count);

    [[nodiscard]] constexpr const char* GetGPUSceneUnsupportedCategoryName(
        GPUSceneUnsupportedCategory category)
    {
        switch (category)
        {
            case GPUSceneUnsupportedCategory::Virtualized:
                return "Virtualized";
            case GPUSceneUnsupportedCategory::SoftwareRaster:
                return "Software raster";
            case GPUSceneUnsupportedCategory::Procedural:
                return "Procedural";
            case GPUSceneUnsupportedCategory::Terrain:
                return "Terrain";
            case GPUSceneUnsupportedCategory::Foliage:
                return "Foliage";
            case GPUSceneUnsupportedCategory::Groom:
                return "Groom";
            case GPUSceneUnsupportedCategory::Particles:
                return "Particles";
            case GPUSceneUnsupportedCategory::Fluids:
                return "Fluids";
            case GPUSceneUnsupportedCategory::Skinned:
                return "Skinned";
            case GPUSceneUnsupportedCategory::LegacyModel:
                return "Legacy model";
            case GPUSceneUnsupportedCategory::Tiles:
                return "Tiles";
            case GPUSceneUnsupportedCategory::Cloth:
                return "Cloth";
            case GPUSceneUnsupportedCategory::NotExtractable:
                return "Not extractable";
            case GPUSceneUnsupportedCategory::Count:
                break;
        }
        return "Unknown";
    }

    // Per-kind registry telemetry: the same shape for every record kind, so
    // the profiler panel and the tests treat the kinds uniformly.
    struct GPUSceneKindStats
    {
        u32 m_Live = 0;
        u32 m_SlotCount = 0;
        u32 m_BufferCapacity = 0;
        u32 m_FreeSlots = 0;
        u32 m_RetiredSlots = 0;
        // CPU tombstones beyond the last shader-addressable slot (#2041).
        u32 m_UnpublishedTailSlots = 0;
        u64 m_UploadBytes = 0;
    };

    // Foliage representation census (issue #1230).
    //
    // Each terrain owns a transform-only instance. Its dense local table
    // carries the individual plants through card, mesh and impostor draws.
    // These counts come from FoliageInstanceRegistry, which now gives every
    // plant a stable id, bounds, a material association and explicit
    // representation metadata. They are deliberately plain u32s rather than a
    // reference to the foliage types: diagnostics must not drag a Terrain
    // header into the renderer's core type header.
    struct GPUSceneFoliageStats
    {
        // Plants with canonical identity this frame.
        u32 m_CanonicalInstances = 0;
        // Of those, how each is represented.
        u32 m_MeshCardInstances = 0;
        u32 m_ImpostorInstances = 0;
        // Plants whose near field is the layer's authored plant mesh (#1233).
        u32 m_AuthoredMeshInstances = 0;
        // Canonical, but the raster path draws nothing for them. With only the
        // billboard card path this is legitimately 0 in a healthy scene — every
        // placed plant is drawable — so read m_UnsupportedVariants below for
        // the signal that actually moves today.
        u32 m_UnsupportedInstances = 0;
        // Layers whose AUTHORED representation is unavailable — an impostor
        // atlas that failed to bake, or an authored MeshPath that would not
        // load (#1233). Both fall back to the flat card, loudly. The plants
        // still draw; the variant does not.
        u32 m_UnsupportedVariants = 0;
        u32 m_SpatialGroups = 0;

        [[nodiscard]] auto operator==(const GPUSceneFoliageStats&) const -> bool = default;
    };

    // Animated-surface census (issue #1228).
    //
    // Before this, every skinned entity was one "Skinned" unsupported tick — a
    // placeholder that said nothing about whether the renderer could represent
    // the surface, only that somebody had counted it. The category still ticks,
    // but now it means what it says: an animated entity the canonical records
    // could NOT take. What the records DID take is here.
    //
    // The two unsupported figures are deliberately separate and neither is
    // derivable from the other. m_UnsupportedInstances counts SUBMESHES that
    // were offered and produced no record; m_UnsupportedVariants counts
    // ENTITIES whose animated variant the canonical path does not attempt at
    // all (a skinned virtual mesh, which rides the cluster-LOD DAG and is
    // counted under Virtualized). Collapsing them would make "the records take
    // everything" and "nothing was ever offered" read identically, which is the
    // failure the foliage census was added to stop (issue #1230).
    struct GPUSceneAnimatedStats
    {
        // Animated submeshes that reached a canonical instance record this frame.
        u32 m_CanonicalInstances = 0;
        // Of those, how many carry a continuous deformation revision, i.e. a
        // previous pose a velocity may legitimately be measured against.
        u32 m_SurfacesWithHistory = 0;
        // Of those, how many had their history dropped this frame. Together with
        // the line above this partitions m_CanonicalInstances, so a third
        // number that is neither would be a bug in the producer.
        u32 m_SurfacesWithoutHistory = 0;
        // Distinct animated ENTITIES that reached the records (an entity
        // contributes one here and one instance per submesh above).
        u32 m_CanonicalEntities = 0;
        // Animated submeshes offered to the records that produced none.
        u32 m_UnsupportedInstances = 0;
        // Animated entities whose variant the canonical path does not attempt.
        u32 m_UnsupportedVariants = 0;

        [[nodiscard]] auto operator==(const GPUSceneAnimatedStats&) const -> bool = default;
    };

    struct GPUSceneFrameStats
    {
        GPUSceneKindStats m_Instances;
        // Live instances whose previous pose came from an earlier commit.
        u32 m_InstancesWithHistory = 0;
        // Rows ExtractRigidInstances staged this frame: the crowd's ray proxies,
        // which only a ray reads. 0 while nothing traces (#2167).
        u32 m_CrowdRayRecords = 0;
        GPUSceneKindStats m_Geometries;
        GPUSceneKindStats m_Materials;
        GPUSceneKindStats m_Lights;
        GPUSceneKindStats m_Environments;
        u32 m_BufferGrowthEvents = 0;
        u32 m_UnsupportedTotal = 0;
        // The sum of the five per-kind upload figures.
        u64 m_UploadBytes = 0;
        f64 m_ExtractionTimeMs = 0.0;
        std::array<u32, GPUSceneUnsupportedCategoryCount> m_UnsupportedCounts{};
        GPUSceneFoliageStats m_Foliage;
        GPUSceneAnimatedStats m_Animated;
    };

    struct GPUSceneFrameUpdate
    {
        TArray<GPUSceneDirtyRange> m_InstanceDirtyRanges;
        TArray<GPUSceneDirtyRange> m_GeometryDirtyRanges;
        TArray<GPUSceneDirtyRange> m_MaterialDirtyRanges;
        TArray<GPUSceneDirtyRange> m_LightDirtyRanges;
        TArray<GPUSceneDirtyRange> m_EnvironmentDirtyRanges;
        GPUSceneFrameStats m_Stats;
        // Upload ranges include raster-only parents. Ray histories depend
        // on changes to instances that can participate in tracing.
        bool m_RayInstancesChanged = false;
    };

    enum class GPUSceneGeometryKind : u32
    {
        IndexedMesh,
        VirtualTriangles,
        Curves,
    };

    struct GPUSceneGeometryKey
    {
        // For source topology the two identities are the asset and its
        // topology revision. The kind separates them from RHI handle hashes.
        u64 m_VertexBuffer = 0;
        u64 m_IndexBuffer = 0;
        u32 m_SubmeshIndex = 0;
        GPUSceneGeometryKind m_Kind = GPUSceneGeometryKind::IndexedMesh;

        [[nodiscard]] auto operator<=>(const GPUSceneGeometryKey&) const = default;
    };

    struct GPUSceneInstanceKey
    {
        u64 m_EntityId = 0;
        GPUSceneGeometryKey m_Geometry;
        u64 m_InstanceId = 0;

        [[nodiscard]] auto operator<=>(const GPUSceneInstanceKey&) const = default;
    };

    struct GPUSceneMaterialKey
    {
        u64 m_Owner = 0;
        u32 m_Slot = 0;
        u32 m_Source = 0; // GPUSceneMaterialSource

        [[nodiscard]] auto operator<=>(const GPUSceneMaterialKey&) const = default;
    };

    // One light component of one entity. An entity may own several lights of
    // different types; a type change is a different key, i.e. a new identity.
    struct GPUSceneLightKey
    {
        u64 m_EntityId = 0;
        u32 m_Type = 0; // GPUSceneLightType

        [[nodiscard]] auto operator<=>(const GPUSceneLightKey&) const = default;
    };

    // Owner 0 is the renderer's published global environment. Reflection
    // probes and other future environments take their entity id.
    struct GPUSceneEnvironmentKey
    {
        u64 m_Owner = 0;

        [[nodiscard]] auto operator<=>(const GPUSceneEnvironmentKey&) const = default;
    };

    struct GPUSceneGeometryInput
    {
        // Logical raster ranges have no dedicated vertex or index buffer.
        RHI::ResourceHandle m_VertexBuffer{};
        RHI::ResourceHandle m_IndexBuffer{};
        u64 m_VertexAddress = 0;
        u64 m_IndexAddress = 0;
        u32 m_VertexFormat = 0;
        u32 m_IndexFormat = 0;
        u32 m_FirstIndex = 0;
        u32 m_IndexCount = 0;
        i32 m_BaseVertex = 0;
        u32 m_VertexCount = 0;
        u32 m_Flags = 0;

        [[nodiscard]] auto operator==(const GPUSceneGeometryInput&) const -> bool = default;
    };

    // Logical primitive ranges survive cluster cut changes, page eviction,
    // ribbon expansion and proxy rebuilds. Neither range addresses a BLAS.
    struct GPUSceneRasterGeometry
    {
        GPUSceneGeometryKey m_Key;
        GPUSceneGeometryInput m_Input;

        [[nodiscard]] static GPUSceneRasterGeometry VirtualTriangles(u64 asset, u32 submesh, u32 triangles)
        {
            // Triangle i is local to this source submesh, independent of
            // other parts of the asset and of the current DAG cut.
            return { { asset, triangles, submesh, GPUSceneGeometryKind::VirtualTriangles },
                     { .m_IndexCount = triangles * 3u, .m_Flags = GPUSceneGeometryFlagVirtualTriangles } };
        }

        [[nodiscard]] static GPUSceneRasterGeometry Curves(u64 asset, u64 revision, u32 curves, u32 points, bool spline)
        {
            // IndexCount counts curve ranges in the cooked offset table,
            // VertexCount counts control points. Binding roots use the base
            // curve ordinal even while two different LODs cross-fade.
            const auto format = spline ? GPUSceneVertexFormat::BSplineCurve : GPUSceneVertexFormat::LinearCurve;
            const u64 topology = (static_cast<u64>(points) << 32u) | curves;
            return { { asset, revision ^ topology, std::to_underlying(format), GPUSceneGeometryKind::Curves },
                     { .m_VertexFormat = std::to_underlying(format), .m_IndexCount = curves, .m_VertexCount = points, .m_Flags = GPUSceneGeometryFlagCurves } };
        }
    };

    struct GPUSceneInstanceInput
    {
        glm::mat4 m_WorldTransform{ 1.0f };
        GPUSceneMaterialKey m_Material{};
        u32 m_VisibilityMask = std::numeric_limits<u32>::max();
        u32 m_Flags = 0;
        // Issue #1228. Left at 0/0 by every rigid producer, which is why the
        // encoder only sets GPUSceneInstanceFlagAnimated when a caller asked
        // for it: 0 == 0 reads as "no history", and a rigid instance claiming
        // a dropped deformation history would be a lie the raster path could
        // act on. SkeletonData::m_DeformationRevision is the source.
        u32 m_DeformationRevision = 0;
        u32 m_PrevDeformationRevision = 0;
        u32 m_DeformationResetCause = 0;
        // Issue #1229. Advances only when the deformed vertex stream was
        // actually rewritten; see GPUSceneInstance::DeformedContentRevision.
        u32 m_DeformedContentRevision = 0;
        // Issue #1691: GPUSceneInstance::Tint. White unless the producer has a
        // per-instance colour, which today is InstancedMeshComponent alone.
        glm::vec3 m_Tint{ 1.0f };
    };

    // What an extraction caller knows about the DEFORMATION of the surface it
    // is staging (issue #1228). Default-constructed means "rigid", which is
    // what every pre-existing caller means, so the parameter can be added to
    // the extraction entry point without touching them.
    //
    // Deliberately plain integers rather than a reference to Skeleton or
    // DeformationHistoryResetCause: this header is the renderer's core type
    // header and must not drag the Animation subsystem into every translation
    // unit that describes a record. Scene, which holds both, does the
    // conversion — the same reason GPUSceneFoliageStats carries plain counts.
    struct GPUSceneAnimatedSurface
    {
        bool m_IsAnimated = false;
        u32 m_DeformationRevision = 0;
        u32 m_PrevDeformationRevision = 0;
        // Animation::DeformationHistoryResetCause, widened.
        u32 m_ResetCause = 0;

        // The entity's current final bone matrices (issue #1229), which the
        // deformed-vertex producer skins with. Borrowed for the duration of the
        // extraction call and never retained: the caller owns them and rewrites
        // them every tick, so the producer COPIES what it needs into its own
        // per-frame staging before returning.
        //
        // A raw pointer and a count rather than a std::span, for one concrete
        // reason: std::span is not equality-comparable, so a span member would
        // delete this struct's defaulted operator==. The pair keeps the struct
        // comparable — and comparing palette IDENTITY rather than contents is
        // the right meaning for a borrowed view anyway.
        //
        // Empty on a rigid surface, and empty is also what an animated surface
        // whose skeleton has no palette yet carries. The producer treats both
        // as "cannot deform this", counts the refusal, and the surface stays
        // out of the TLAS rather than entering it at rest.
        const glm::mat4* m_BonePalette = nullptr;
        u32 m_BoneCount = 0;

        // Everything OTHER than the bone palette that changes this surface's
        // vertices, folded to one value by the caller (issue #1229). Today that
        // is the morph weights: they are applied on the CPU straight into the
        // rest vertex buffer, so an expressing head with a still skeleton
        // rewrites its geometry without moving the palette one bit.
        //
        // A HASH rather than the weights themselves because this header must
        // not grow a variable-length payload, and because every consumer asks
        // the same question of it — "is this the same surface as last frame" —
        // which is exactly what a hash answers.
        u64 m_MorphStateHash = 0;

        // Filled by the extraction path from the producer's answer, not by the
        // caller: only the deformed-vertex cache knows whether it rewrote this
        // surface's vertices this frame.
        u32 m_DeformedContentRevision = 0;

        // The verdict the census and the record's consumers share, so
        // "continuous" has one spelling on this side of the seam too.
        [[nodiscard]] constexpr bool HasContinuousDeformation() const
        {
            return m_IsAnimated && m_DeformationRevision == static_cast<u32>(m_PrevDeformationRevision + 1u);
        }

        [[nodiscard]] auto operator==(const GPUSceneAnimatedSurface&) const -> bool = default;
    };

    // A texture as a record carries it: the RHI identity plus the heap offset
    // resolved for it at extraction (GPUSceneHeapOffsetUnresolved when the
    // heap is not enabled).
    struct GPUSceneTextureRef
    {
        RHI::ResourceHandle m_Handle;
        u32 m_HeapOffset = GPUSceneHeapOffsetUnresolved;

        [[nodiscard]] auto operator==(const GPUSceneTextureRef&) const -> bool = default;
    };

    struct GPUSceneMaterialInput
    {
        glm::vec4 m_BaseColorFactor{ 1.0f };
        glm::vec4 m_EmissiveFactor{ 0.0f };
        f32 m_MetallicFactor = 0.0f;
        f32 m_RoughnessFactor = 1.0f;
        f32 m_NormalScale = 1.0f;
        f32 m_OcclusionStrength = 1.0f;
        f32 m_AlphaCutoff = 0.5f;
        u32 m_AlphaMode = 0;
        u32 m_MaterialKind = 0;
        u32 m_SkinProfileSlot = kSkinProfileSlotNone;
        // GPUSceneMaterialFlag bits other than Active and the *Map bits, which
        // the encoder derives.
        u32 m_Flags = 0;
        GPUSceneTextureRef m_Albedo;
        GPUSceneTextureRef m_MetallicRoughness;
        GPUSceneTextureRef m_Normal;
        GPUSceneTextureRef m_Occlusion;
        GPUSceneTextureRef m_Emissive;
    };

    // Authored, world-space. The registry shifts the position by the frame's
    // render origin when it encodes the record.
    struct GPUSceneLightInput
    {
        u32 m_Type = std::to_underlying(GPUSceneLightType::Point);
        glm::vec3 m_Position{ 0.0f };
        glm::vec3 m_Direction{ 0.0f, -1.0f, 0.0f };
        glm::vec3 m_Color{ 1.0f };
        f32 m_Intensity = 1.0f;
        f32 m_Range = 0.0f;
        f32 m_Radius = 0.0f;
        f32 m_InnerCutoffDegrees = 0.0f;
        f32 m_OuterCutoffDegrees = 0.0f;
        f32 m_Attenuation = 0.0f;
        f32 m_SpotFalloff = 1.0f;
        bool m_CastShadows = false;
    };

    struct GPUSceneEnvironmentInput
    {
        GPUSceneTextureRef m_Environment;
        GPUSceneTextureRef m_Irradiance;
        GPUSceneTextureRef m_Prefilter;
        GPUSceneTextureRef m_BRDFLut;
        f32 m_Intensity = 1.0f;
    };

    // ------------------------------------------------------------------------
    // Record encoders. One function per kind, used by the registry at commit
    // and by tests and adapters that need the record for an input without a
    // registry. The stable index and generation are the caller's; the defaults
    // encode a record that belongs to no slot (what the raster adapter reads).
    // ------------------------------------------------------------------------

    [[nodiscard]] inline GPUSceneMaterial EncodeGPUSceneMaterial(const GPUSceneMaterialInput& input,
                                                                 u32 stableIndex = GPUSceneHandle::InvalidIndex,
                                                                 u32 generation = 0)
    {
        GPUSceneMaterial record{};
        record.BaseColorFactor = input.m_BaseColorFactor;
        record.EmissiveFactor = input.m_EmissiveFactor;
        record.MetallicFactor = input.m_MetallicFactor;
        record.RoughnessFactor = input.m_RoughnessFactor;
        record.NormalScale = input.m_NormalScale;
        record.OcclusionStrength = input.m_OcclusionStrength;
        record.AlphaCutoff = input.m_AlphaCutoff;
        record.AlphaMode = input.m_AlphaMode;
        record.MaterialKind = input.m_MaterialKind;
        record.SkinProfileSlot = input.m_SkinProfileSlot;

        // The map bits and Active are the encoder's: they reflect the supplied
        // handles, never a bit a caller left in m_Flags.
        constexpr u32 encoderOwnedFlags = GPUSceneMaterialFlagActive | GPUSceneMaterialFlagAlbedoMap |
                                          GPUSceneMaterialFlagMetallicRoughnessMap | GPUSceneMaterialFlagNormalMap |
                                          GPUSceneMaterialFlagOcclusionMap | GPUSceneMaterialFlagEmissiveMap;
        u32 flags = (input.m_Flags & ~encoderOwnedFlags) | GPUSceneMaterialFlagActive;
        const auto encodeTexture = [&flags](const GPUSceneTextureRef& texture, u32 presentFlag, u32& index,
                                            u32& textureGeneration, u32& heapOffset)
        {
            index = texture.m_Handle.Index;
            textureGeneration = texture.m_Handle.Generation;
            heapOffset = texture.m_Handle.IsValid() ? texture.m_HeapOffset : GPUSceneHeapOffsetUnresolved;
            if (texture.m_Handle.IsValid())
            {
                flags |= presentFlag;
            }
        };
        encodeTexture(input.m_Albedo, GPUSceneMaterialFlagAlbedoMap, record.AlbedoTextureIndex,
                      record.AlbedoTextureGeneration, record.AlbedoHeapOffset);
        encodeTexture(input.m_MetallicRoughness, GPUSceneMaterialFlagMetallicRoughnessMap,
                      record.MetallicRoughnessTextureIndex, record.MetallicRoughnessTextureGeneration,
                      record.MetallicRoughnessHeapOffset);
        encodeTexture(input.m_Normal, GPUSceneMaterialFlagNormalMap, record.NormalTextureIndex,
                      record.NormalTextureGeneration, record.NormalHeapOffset);
        encodeTexture(input.m_Occlusion, GPUSceneMaterialFlagOcclusionMap, record.OcclusionTextureIndex,
                      record.OcclusionTextureGeneration, record.OcclusionHeapOffset);
        encodeTexture(input.m_Emissive, GPUSceneMaterialFlagEmissiveMap, record.EmissiveTextureIndex,
                      record.EmissiveTextureGeneration, record.EmissiveHeapOffset);
        record.Flags = flags;
        record.StableIndex = stableIndex;
        record.Generation = generation;
        return record;
    }

    // The texture IDENTITY of a material record: every lane's RHI index and
    // generation, never a heap offset. One projection, so a lane the encoder
    // carries is part of the identity rule by construction.
    [[nodiscard]] constexpr std::array<u32, 10> GPUSceneMaterialTextureIdentity(const GPUSceneMaterial& record)
    {
        return { record.AlbedoTextureIndex, record.AlbedoTextureGeneration,
                 record.MetallicRoughnessTextureIndex, record.MetallicRoughnessTextureGeneration,
                 record.NormalTextureIndex, record.NormalTextureGeneration,
                 record.OcclusionTextureIndex, record.OcclusionTextureGeneration,
                 record.EmissiveTextureIndex, record.EmissiveTextureGeneration };
    }

    // The identity rule for materials, applied to two encodings of the same
    // key: true when the edit keeps the generation. Compared on the RHI
    // texture identity, never on heap offsets, so a heap re-resolve after a
    // reset does not read as a texture swap.
    [[nodiscard]] inline bool IsCompatibleGPUSceneMaterialEdit(const GPUSceneMaterial& previous,
                                                               const GPUSceneMaterial& next)
    {
        // Material kind and skin profile select surface transport. An edit that flips one has to advance the slot
        // generation and invalidate the histories keyed on it. Left out, a
        // material re-authored from Generic to Skin — or repointed at another
        // profile — would keep a generation that says nothing changed.
        return previous.AlphaMode == next.AlphaMode &&
               previous.MaterialKind == next.MaterialKind && previous.SkinProfileSlot == next.SkinProfileSlot &&
               GPUSceneMaterialTextureIdentity(previous) == GPUSceneMaterialTextureIdentity(next);
    }

    // The cone cosines come from LightCommon.h's SpotConeCosine, the one
    // expression the raster packing and the reference path tracer share, so
    // the adapter's output is bit-identical to the pre-record packing.
    [[nodiscard]] inline GPUSceneLight EncodeGPUSceneLight(const GPUSceneLightInput& input,
                                                           const glm::vec3& renderOrigin,
                                                           u32 stableIndex = GPUSceneHandle::InvalidIndex,
                                                           u32 generation = 0)
    {
        const auto type = static_cast<GPUSceneLightType>(input.m_Type);
        const bool directional = type == GPUSceneLightType::Directional;
        const bool spot = type == GPUSceneLightType::Spot;
        const bool sphere = type == GPUSceneLightType::SphereArea;

        GPUSceneLight record{};
        record.PositionAndRange = directional ? glm::vec4(0.0f)
                                              : glm::vec4(input.m_Position - renderOrigin, input.m_Range);
        // A spot direction is sanitised here as well as at the Scene producer
        // (LightCommon.h), so any producer of the record gets a finite,
        // non-zero direction the adapter can normalise. Valid directions pass
        // through unchanged, so the Scene path stays bit-identical.
        record.DirectionAndRadius = glm::vec4(spot ? SanitizeSpotLightDirection(input.m_Direction) : input.m_Direction,
                                              sphere ? input.m_Radius : 0.0f);
        record.ColorAndIntensity = glm::vec4(input.m_Color, input.m_Intensity);
        const f32 innerCosine = spot ? SpotConeCosine(input.m_InnerCutoffDegrees) : 0.0f;
        const f32 outerCosine = spot ? SpotConeCosine(input.m_OuterCutoffDegrees) : 0.0f;
        const f32 attenuation = (directional || sphere) ? 0.0f : input.m_Attenuation;
        const f32 spotFalloff = spot ? input.m_SpotFalloff : 0.0f;
        record.ShapeParams = glm::vec4(innerCosine, outerCosine, attenuation, spotFalloff);
        record.Type = input.m_Type;
        record.Flags = GPUSceneLightFlagActive | (input.m_CastShadows ? GPUSceneLightFlagCastShadows : 0u);
        record.StableIndex = stableIndex;
        record.Generation = generation;
        return record;
    }

    [[nodiscard]] inline GPUSceneEnvironment EncodeGPUSceneEnvironment(const GPUSceneEnvironmentInput& input,
                                                                       u32 stableIndex = GPUSceneHandle::InvalidIndex,
                                                                       u32 generation = 0)
    {
        GPUSceneEnvironment record{};
        const auto encodeTexture = [](const GPUSceneTextureRef& texture, u32& index, u32& textureGeneration,
                                      u32& heapOffset)
        {
            index = texture.m_Handle.Index;
            textureGeneration = texture.m_Handle.Generation;
            heapOffset = texture.m_Handle.IsValid() ? texture.m_HeapOffset : GPUSceneHeapOffsetUnresolved;
        };
        encodeTexture(input.m_Environment, record.EnvironmentIndex, record.EnvironmentGeneration,
                      record.EnvironmentHeapOffset);
        encodeTexture(input.m_Irradiance, record.IrradianceIndex, record.IrradianceGeneration,
                      record.IrradianceHeapOffset);
        encodeTexture(input.m_Prefilter, record.PrefilterIndex, record.PrefilterGeneration,
                      record.PrefilterHeapOffset);
        encodeTexture(input.m_BRDFLut, record.BRDFLutIndex, record.BRDFLutGeneration, record.BRDFLutHeapOffset);
        record.Intensity = input.m_Intensity;
        record.Flags = GPUSceneEnvironmentFlagActive;
        if (input.m_Irradiance.m_Handle.IsValid() && input.m_Prefilter.m_Handle.IsValid() &&
            input.m_BRDFLut.m_Handle.IsValid())
        {
            record.Flags |= GPUSceneEnvironmentFlagIBL;
        }
        if (input.m_Environment.m_Handle.IsValid())
        {
            record.Flags |= GPUSceneEnvironmentFlagEnvironmentMap;
        }
        record.StableIndex = stableIndex;
        record.Generation = generation;
        return record;
    }

    // The texture identity of an environment record, the same shape as the
    // material projection above.
    [[nodiscard]] constexpr std::array<u32, 8> GPUSceneEnvironmentTextureIdentity(const GPUSceneEnvironment& record)
    {
        return { record.EnvironmentIndex, record.EnvironmentGeneration, record.IrradianceIndex,
                 record.IrradianceGeneration, record.PrefilterIndex, record.PrefilterGeneration,
                 record.BRDFLutIndex, record.BRDFLutGeneration };
    }

    // The identity rule for environments: any texture identity change is a
    // swap and therefore incompatible; intensity is compatible.
    [[nodiscard]] inline bool IsCompatibleGPUSceneEnvironmentEdit(const GPUSceneEnvironment& previous,
                                                                  const GPUSceneEnvironment& next)
    {
        return GPUSceneEnvironmentTextureIdentity(previous) == GPUSceneEnvironmentTextureIdentity(next);
    }
} // namespace OloEngine
