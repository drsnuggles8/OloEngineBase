#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/RHI/RHITypes.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Core/Timestep.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include <glm/glm.hpp>

namespace OloEngine
{
    class ComputeShader;
    class Texture2D;
    class UniformBuffer;

    /**
     * @brief Camera-following snow accumulation & deformation system.
     *
     * Maintains an R32F snow-depth texture (clipmap) that is updated each
     * frame by compute shaders:
     *   - Snow_Accumulate.comp — uniform growth, melt and stamp recovery
     *   - Snow_Deform.comp    — stamp-based deformation from tagged entities
     *   - Snow_Clear.comp     — zeroes the depth buffer on scene load
     *
     * The depth texture is sampled by:
     *   - Terrain TES       — vertex displacement
     *   - Terrain FS / PBR  — snow coverage weight boost
     *
     * Follows the same static-singleton pattern as WindSystem.
     */
    class SnowAccumulationSystem
    {
      public:
        /// Initialize GPU resources (compute shaders, R32F texture, UBO).
        static void Init();

        /// Release GPU resources.
        static void Shutdown();

        /// @return true after Init() succeeds.
        [[nodiscard]] static bool IsInitialized();

        /// Depth in metres without stamps or local particle deposits.
        /// Starting with no snowfall, restoration alone cannot create snow.
        [[nodiscard]] static f32 AdvanceUndisturbedDepth(f32 previous, const SnowAccumulationSettings& settings, f32 seconds);

        /**
         * @brief Run accumulation for this frame.
         *
         * Recenters the clipmap on the camera, dispatches Snow_Accumulate
         * compute, and uploads SnowAccumulationUBOData so terrain/PBR
         * shaders can sample. Deformation (Snow_Deform) is dispatched
         * separately via SubmitDeformers().
         *
         * @param settings   Current scene-level snow accumulation parameters.
         * @param cameraPos  Camera world position (clipmap follows this).
         * @param dt         Frame delta time.
         */
        static void Update(const SnowAccumulationSettings& settings,
                           const glm::vec3& cameraPos,
                           Timestep dt);

        /**
         * @brief Submit deformer stamps for the current frame.
         *
         * Uploads an array of stamp descriptors to the SSBO and dispatches
         * the Snow_Deform compute shader.
         *
         * @param stamps  Packed stamp data: { vec4(posX, posY, posZ, radius), vec4(depth, falloff, compaction, 0) } per stamp.
         * @param count   Number of stamps (each stamp = 2 × vec4 = 32 bytes).
         */
        static void SubmitDeformers(const glm::vec4* stamps, u32 count);

        /// Bind the snow depth texture to TEX_SNOW_DEPTH (slot 30).
        static void BindSnowDepthTexture();

        /// Bind the snow depth texture as a read-write image at the given unit.
        /// Used by Precipitation_Feed.comp to atomically add to the snow depth.
        static void BindSnowDepthImage(u32 imageUnit);

        /// Bind the snow depth texture as a read-write R32UI image for atomic CAS operations.
        /// The float bits are reinterpreted as uint for imageAtomicCompSwap.
        static void BindSnowDepthImageUint(u32 imageUnit);

        /// Get the clipmap parameters for ring 0 (innermost).
        /// @return vec4(snappedCenterX, snappedCenterZ, extent, 1/extent)
        [[nodiscard]] static glm::vec4 GetClipmapParams();

        /// @return The resolution of the snow depth texture in texels per axis.
        [[nodiscard]] static u32 GetTextureResolution();

        /// @return OpenGL texture ID of the snow depth map (for debug overlay).
        [[nodiscard]] static RHI::ResourceHandle GetSnowDepthTextureID();
        // Identity form, for the command layer's redundant-bind cache
        // (issue #691). The raw id stays for the graph/debug paths.
        [[nodiscard]] static RHI::ResourceHandle GetSnowDepthTextureHandle();

        /// Mark the snow depth buffer for clearing; the actual zeroing
        /// occurs during the next Update() pass (via Snow_Clear dispatch).
        static void Reset();

      private:
        // Upload + re-bind the shared Snow_Accumulate/_Deform params block
        // (issue #691). Lazily creates the UBO on first use.
        static void UploadComputeParams(const UBOStructures::SnowComputeUBO& params);

        struct SnowAccumulationData
        {
            Ref<ComputeShader> m_AccumulateShader;
            Ref<ComputeShader> m_DeformShader;
            Ref<ComputeShader> m_ClearShader;
            Ref<Texture2D> m_SnowDepthTexture;    // R32F, 2048×2048
            Ref<UniformBuffer> m_AccumulationUBO; // binding 16
            // Snow_Accumulate/_Deform.comp's former bare uniforms (issue #691)
            // At UBO_SNOW_COMPUTE. Distinct from m_AccumulationUBO
            // above: that one is what the snow SHADING path samples; this is
            // the two computes' own clipmap/rate description, one block shared
            // verbatim by both. C++ twin: UBOStructures::SnowComputeUBO.
            Ref<UniformBuffer> m_ComputeParamsUBO;
            Ref<StorageBuffer> m_DeformerSSBO; // SSBO for deformer stamps (binding 7)
            SnowAccumulationUBOData m_GPUData;

            glm::vec3 m_PrevClipmapCenter = glm::vec3(0.0f);
            u32 m_TextureResolution = 0; // Allocated texture size (authoritative)
            f32 m_UndisturbedDepth = 0.0f;
            bool m_Initialized = false;
            bool m_NeedsClear = true;
        };

        static void ComputeClipmapMatrices(const glm::vec3& center,
                                           const SnowAccumulationSettings& settings);

        static SnowAccumulationData s_Data;
    };
} // namespace OloEngine
