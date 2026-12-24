#pragma once

#include "OloEngine/Core/Base.h"

#if OLO_WITH_VULKAN

#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "Platform/Vulkan/VulkanShader.h"

#include <cstddef>
#include <cstring>
#include <format>
#include <span>
#include <string>
#include <string_view>

namespace OloEngine
{
    enum class VulkanMissingBufferSeverity : u8
    {
        Trace,
        Warning,
        Error,
    };

    // The byte ranges a shader may index the two descriptor heaps in: past the
    // range the driver reserves for itself, and on a slot boundary.
    struct ShaderHeapSlotRange
    {
        u64 FirstByte = 0;
        u64 EndByte = 0;
        u64 Stride = 0;

        [[nodiscard]] constexpr bool Contains(const u32 byteOffset) const
        {
            return Stride != 0 && byteOffset >= FirstByte && byteOffset < EndByte && (byteOffset - FirstByte) % Stride == 0;
        }
    };

    // Whether every heap byte offset in a material block names one of the
    // engine's own texture slots (#2108). A shader on the material heap arm
    // samples whatever descriptor the offset names, and the layers do not check
    // it: an offset in the reserved range names the image the driver's last copy
    // read, and an offset past the end is undefined behaviour. The five map
    // lanes always hold an offset, the null texture's where the material has no
    // map. The thickness lane says "no map" with its own invalid value, so it
    // counts only when the material uses it. The top bit of a map lane chooses
    // the sampler and is no part of the offset (kShaderHeapIsotropicBit, #2168).
    [[nodiscard]] inline bool MaterialHeapLanesAreReadable(const std::span<const u8> block, const ShaderHeapSlotRange& textures)
    {
        using Block = ShaderBindingLayout::PBRMaterialUBO;
        if (block.size() < sizeof(Block))
            return false;
        const auto word = [&block](const sizet offset)
        {
            u32 value = 0;
            std::memcpy(&value, block.data() + offset, sizeof(value));
            return value;
        };
        const auto namesSlot = [&](const sizet offset)
        { return textures.Contains(word(offset) & ~HeapBinding::kShaderHeapIsotropicBit); };
        constexpr sizet kMapLanes = 5; // HeapOffsets[0].xyzw, [1].x
        for (sizet lane = 0; lane < kMapLanes; ++lane)
        {
            if (!namesSlot(offsetof(Block, HeapOffsets) + (lane * sizeof(u32))))
                return false;
        }
        return word(offsetof(Block, UseThicknessMap)) == 0u || namesSlot(offsetof(Block, ThicknessMapHeapOffset));
    }

    // Optional means a reviewed shader declaration with a gate before its read,
    // not a binding number: 17 also holds indirect arguments, 63 also holds
    // bones, foliage and particle data, and 79 also holds the VT bake and
    // indirection-update blocks. Those tenants require real buffers.
    // occupantAbsent must be false when a published buffer failed to resolve an
    // address (e.g. arena exhaustion); that failure is never an optional absence.
    [[nodiscard]] inline VulkanMissingBufferSeverity ClassifyMissingVulkanBuffer(
        std::string_view shaderName, const VulkanShaderBinding& binding, bool occupantAbsent)
    {
        if (binding.BindingKind != VulkanShaderBinding::Kind::StorageBuffer)
            return VulkanMissingBufferSeverity::Warning;

        if (occupantAbsent && binding.Set == 0 && binding.ArrayCount == 1)
        {
            // Both static PBR vertex stages check InstanceData::LightmapScaleOffset
            // before indexing UV2. Unbaked meshes legitimately omit VAO stream 1.
            const bool lightmapShader = shaderName == "PBR_MultiLight" || shaderName == "PBR_GBuffer";
            const bool optionalLightmap = lightmapShader && binding.Binding == ShaderBindingLayout::SSBO_BONE_PULL &&
                                          binding.Name == "OloLightmapUVPull" && binding.Stages == VK_SHADER_STAGE_VERTEX_BIT;

            // CommandDispatch::UploadModelInstance clears the material generation
            // unless BindGPUSceneMaterialsIfNeeded succeeded. oloGPUSceneMaterial
            // returns on generation zero BEFORE indexing the table; unlinked draws
            // use the per-draw material UBO instead (issue #994 / #1190).
            const bool optionalMaterials = shaderName == "PBR_GBuffer" &&
                                           binding.Binding == ShaderBindingLayout::SSBO_INSTANCE_DRAW_INDIRECT &&
                                           binding.Name == "OloGPUSceneMaterials" && binding.Stages == VK_SHADER_STAGE_FRAGMENT_BIT;

            // Terrain VT feedback (issue #1390). b_TerrainVTFeedback is written only
            // by oloVTWriteFeedback, called only from oloVTResolveSurface, which both
            // terrain shaders call only under `useSplatmap && vtParams.Enabled > 0.5`.
            // Enabled comes from TerrainVirtualTexture::FillShaderParams, filled in
            // the same branch that supplies the feedback buffer, and DrawTerrainPatch
            // rejects a partial VT binding set. The VT bake and indirection kernels
            // declare other blocks at this binding; those require real buffers.
            const bool terrainShader = shaderName == "Terrain_PBR" || shaderName == "Terrain_GBuffer";
            const bool optionalVTFeedback = terrainShader && binding.Binding == ShaderBindingLayout::SSBO_TERRAIN_VT &&
                                            binding.Name == "TerrainVTFeedback" && binding.Stages == VK_SHADER_STAGE_FRAGMENT_BIT;

            // Terrain GPU-driven LOD (issue #714). b_TerrainVisibleNodes is read
            // only by oloTerrainApplyGpuDrivenNode under `u_TerrainGpuDriven != 0`,
            // and Scene sets GpuDrivenMode = 1 only on the draw that supplies the
            // node list (DrawTerrainPatch refuses one buffer without the other).
            // Every CHUNK draw -- the shadow casters always, the lit chunks before
            // the GPU quadtree has its buffers, e.g. the first frames after a
            // scene swap -- runs with the flag at 0 and declares the block all the
            // same; found live after a Play stop (#1533).
            const bool gpuDrivenTerrain = terrainShader || shaderName == "Terrain_Depth";
            const bool optionalVisibleNodes = gpuDrivenTerrain &&
                                              binding.Binding == ShaderBindingLayout::SSBO_TERRAIN_VISIBLE_NODES &&
                                              binding.Name == "TerrainVisibleNodes" &&
                                              binding.Stages == VK_SHADER_STAGE_VERTEX_BIT;
            if (optionalLightmap || optionalMaterials || optionalVTFeedback || optionalVisibleNodes)
                return VulkanMissingBufferSeverity::Trace;
        }
        return VulkanMissingBufferSeverity::Error;
    }

    // A trace for a designed absence must not consume the later ERROR for an
    // address-resolution failure. Namespaces and declarations also stay distinct.
    [[nodiscard]] inline std::string MissingVulkanBufferDiagnosticKey(
        std::string_view shaderName, const VulkanShaderBinding& binding, VulkanMissingBufferSeverity severity)
    {
        return std::format("{}:{}:{}:{}:{}:{}", shaderName, binding.Set, binding.Binding,
                           static_cast<u32>(binding.BindingKind), binding.Name.ToView(), static_cast<u32>(severity));
    }
} // namespace OloEngine

#endif // OLO_WITH_VULKAN
