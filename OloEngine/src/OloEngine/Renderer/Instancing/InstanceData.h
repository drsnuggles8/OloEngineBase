#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Templates/UnrealTypeTraits.h"

#include <glm/glm.hpp>

#include <cmath>
#include <cstddef>
#include <span>

namespace OloEngine
{
    // The "no canonical link" value of InstanceData::GPUSceneRef. Zero in the
    // two generation lanes is what a consumer tests: GPUSceneTypes.h reserves
    // generation zero as invalid, so a link can never be mistaken for one.
    inline constexpr u32 GPUSceneDrawRefUnlinked = 0u;

    // @brief Per-instance data uploaded to the instance SSBO (binding = SSBO_INSTANCE_DATA).
    //
    // Layout mirrors std430 packing rules. The instance buffer is an array of these
    // structs and is indexed in shaders via `gl_InstanceIndex`. Non-instanced draws
    // bind a single-element InstanceBuffer so the same shader code path works in
    // both cases.
    //
    // Field-by-field mapping for shaders migrating from the legacy ModelUBO (binding = 3):
    //   u_Model      -> instances[gl_InstanceIndex].Transform
    //   u_Normal     -> instances[gl_InstanceIndex].Normal
    //   u_PrevModel  -> instances[gl_InstanceIndex].PrevTransform
    //   u_EntityID   -> instances[gl_InstanceIndex].EntityID
    //
    // Color and Custom are new and used by the explicit instancing path
    // (InstancedMeshComponent): Color tints per-instance, Custom is a free float
    // (wind sway phase, health-bar fill, etc.).
    struct InstanceData
    {
        glm::mat4 Transform = glm::mat4(1.0f);     // world transform
        glm::mat4 Normal = glm::mat4(1.0f);        // transpose(inverse(Transform)), supplied CPU-side
        glm::mat4 PrevTransform = glm::mat4(1.0f); // previous-frame world transform for motion vectors
        glm::vec4 Color = glm::vec4(1.0f);         // per-instance tint
        i32 EntityID = -1;                         // editor picking; -1 = no entity
        f32 Custom = 0.0f;                         // free per-instance float
        // Persistent CPU identity used by GPU Scene temporal matching. It
        // occupies the former 8-byte padding lane, so the SSBO stride and all
        // following field offsets remain unchanged. Zero means unassigned;
        // InstancedMeshComponent assigns a unique non-zero value before use.
        u64 StableID = 0;
        // Lightmap atlas region (issue #439): the fragment stage addresses this
        // instance's charts in the scene lightmap atlas as uv2 * xy + zw. All
        // zeros (the default) means "no lightmap" — the shader's ambient ladder
        // falls through to probes/IBL, so non-lightmapped draws need no writes.
        glm::vec4 LightmapScaleOffset = glm::vec4(0.0f);
        // Canonical GPU Scene reference (issue #994): the slot and generation
        // of the GPUSceneInstance this draw was extracted as, and of the
        // GPUSceneMaterial that instance resolved to. This is the LINK, not a
        // copy: the record stays the authority, and a consumer re-validates the
        // generation before it reads the slot, exactly as GPUSceneTypes.h
        // requires of any handle held across a frame boundary.
        //
        // Crowd culling precedes the global commit. Its owner-local raster
        // link uses x = row + 1 and StableID, with both generations zero.
        // The shader must never interpret that row as a global slot.
        // A zero generation means "this draw carries no global link" — a
        // legacy adapter submitted it (GPUSceneLegacyAdapters.h) or its record
        // was retired between extraction and dispatch. Every consumer must then
        // fall back to the per-draw UBO it read before; unsupported geometry
        // must never disappear because its link is absent.
        glm::uvec4 GPUSceneRef = glm::uvec4(GPUSceneDrawRefUnlinked);
        // Current and previous frame addresses (+1) in this SSBO's clip atlas,
        // packed UNORM16 interpolation weights (current low), and bone count.
        // Zero addresses select the conventional animation UBOs. On a
        // merged rigid HLOD only, (0, 0, vertexShift, 0) in record zero
        // selects each source by vertex block (FarFieldLOD.glsl).
        glm::uvec4 CrowdPose{ 0u };

        // Freshly authored placements and transient proxies have no earlier
        // pose. Never call this when updating an existing member.
        void InitializePlacement()
        {
            Normal = glm::transpose(glm::inverse(Transform));
            this->PrevTransform = this->Transform;
        }

        // Before classification both addresses are zero. The fourth lane then
        // carries the authored clip index + 1 (zero inherits the owner's clip).
        // Classification replaces the input metadata in its private output.
        [[nodiscard]] i32 GetCrowdClipIndex() const
        {
            return CrowdPose.w ? static_cast<i32>(CrowdPose.w - 1u) : -1;
        }
        void SetCrowdClipIndex(i32 index)
        {
            CrowdPose = glm::uvec4(0, 0, 0, index < 0 ? 0u : static_cast<u32>(index) + 1u);
        }
    };

    // What InstanceData::Color means (issue #1691): its rgb multiplies the
    // material's base colour on every path that shades the instance, raster and
    // ray-traced; its alpha is NOT applied. Applying it would have to reach the
    // depth prepass, every shadow program and the ray-traced alpha test as
    // well, or a masked instance would cast a shadow that does not match its
    // silhouette. So an authored alpha other than 1 is a value the renderer
    // drops, and the producer reports it rather than dropping it silently: this
    // counts the instances a report has to name.
    [[nodiscard]] inline sizet CountInstancesWithIgnoredAlpha(std::span<const InstanceData> instances)
    {
        constexpr f32 kOpaqueTolerance = 1.0e-4f;
        sizet count = 0;
        for (const InstanceData& instance : instances)
        {
            // A non-finite alpha is "not 1" as well: !(x <= tolerance) is true for NaN.
            if (!(std::abs(instance.Color.a - 1.0f) <= kOpaqueTolerance))
                ++count;
        }
        return count;
    }

    // Whether any instance authored a tint, i.e. a colour whose rgb is not
    // white. A draw that cannot apply the tint asks this before it says so.
    [[nodiscard]] inline bool AnyInstanceIsTinted(std::span<const InstanceData> instances)
    {
        constexpr f32 kWhiteTolerance = 1.0e-4f;
        for (const InstanceData& instance : instances)
        {
            for (i32 channel = 0; channel < 3; ++channel)
            {
                if (!(std::abs(instance.Color[channel] - 1.0f) <= kWhiteTolerance))
                    return true;
            }
        }
        return false;
    }

    // The tint a CPU-side consumer multiplies a base colour by: the GPU Scene
    // record the ray-traced paths read, and the lightmap bake's reference
    // material. Each channel is clamped to zero from below, and a colour with a
    // non-finite channel is white, which is what the scene and placement loaders
    // turn one into. A path tracer cannot be handed a negative or NaN albedo:
    // it does not render that surface black, it poisons every path that
    // touches it.
    [[nodiscard]] inline glm::vec3 InstanceTint(const glm::vec4& color)
    {
        const glm::vec3 rgb(color);
        if (!(std::isfinite(rgb.r) && std::isfinite(rgb.g) && std::isfinite(rgb.b)))
            return glm::vec3(1.0f);
        return glm::max(rgb, glm::vec3(0.0f));
    }

    // GPU payload owns only numerical values and carries no interior pointers.
    template<>
    struct TIsTriviallyRelocatable<InstanceData>
    {
        static constexpr bool Value = TIsTriviallyRelocatable<decltype(InstanceData::Transform)>::Value &&
                                      TIsTriviallyRelocatable<decltype(InstanceData::Normal)>::Value &&
                                      TIsTriviallyRelocatable<decltype(InstanceData::PrevTransform)>::Value &&
                                      TIsTriviallyRelocatable<decltype(InstanceData::Color)>::Value &&
                                      TIsTriviallyRelocatable<decltype(InstanceData::EntityID)>::Value &&
                                      TIsTriviallyRelocatable<decltype(InstanceData::Custom)>::Value &&
                                      TIsTriviallyRelocatable<decltype(InstanceData::StableID)>::Value &&
                                      TIsTriviallyRelocatable<decltype(InstanceData::LightmapScaleOffset)>::Value &&
                                      TIsTriviallyRelocatable<decltype(InstanceData::GPUSceneRef)>::Value &&
                                      TIsTriviallyRelocatable<decltype(InstanceData::CrowdPose)>::Value;
    };

    // std430 size assertion. Layout (offset, size):
    //   Transform           (  0, 64)
    //   Normal              ( 64, 64)
    //   PrevTransform       (128, 64)
    //   Color               (192, 16)
    //   EntityID            (208,  4)
    //   Custom              (212,  4)
    //   StableID           (216,  8)
    //   LightmapScaleOffset (224, 16)
    //   GPUSceneRef         (240, 16)
    //   CrowdPose           (256, 16)
    // Total: 272 bytes, divisible by 16 (mat4 alignment) so array stride is 272 with no end padding.
    // A drift here means the C++ struct and GLSL block disagree and the shader will read garbage.
    static_assert(sizeof(InstanceData) == 272, "InstanceData std430 size drifted from GLSL expectation (272 B)");
    static_assert(offsetof(InstanceData, LightmapScaleOffset) == 224);
    static_assert(offsetof(InstanceData, GPUSceneRef) == 240);
    static_assert(offsetof(InstanceData, CrowdPose) == 256);
    static_assert(sizeof(InstanceData) % 16 == 0, "InstanceData size must be 16-byte aligned for std430 array stride");
} // namespace OloEngine
