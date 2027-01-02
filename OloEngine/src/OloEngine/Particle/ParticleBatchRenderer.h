#pragma once

#include "OloEngine/Renderer/RHI/RHITypes.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Camera/Camera.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Renderer/Mesh.h"

#include <glm/glm.hpp>
#include <span>

namespace OloEngine
{
    class GPUParticleSystem;
    class RGBuilder;
    struct DrawTargetSignature;
    // Per-instance data for particle instanced rendering.
    // NOTE: PascalCase fields are intentional — this struct maps directly to GPU vertex/instance attributes.
    struct ParticleInstance
    {
        glm::vec4 PositionSize;     // xyz = world position, w = size
        glm::vec4 Color;            // rgba
        glm::vec4 UVRect;           // minU, minV, maxU, maxV
        glm::vec4 VelocityRotation; // xyz = velocity, w = rotation (radians)
        f32 StretchFactor;          // 0 = billboard, >0 = stretched (speed * lengthScale)
        int EntityID;               // editor picking
        glm::vec4 PrevPosition;     // xyz = previous-frame world position, w = previous-frame size (for RT3 velocity)
        f32 PrevRotation;           // previous-frame rotation in radians (for RT3 velocity quad basis)
        f32 Pad0;                   // pad to 16-byte alignment for next instance
    };

    // Per-instance data for mesh particle rendering (std140 UBO layout).
    // NOTE: PascalCase fields are intentional — this struct maps directly to GPU uniform data.
    struct MeshParticleInstance
    {
        glm::mat4 Model;     // 64 bytes
        glm::vec4 Color;     // 16 bytes
        glm::ivec4 IDs;      // 16 bytes (x = EntityID, yzw = padding)
        glm::mat4 PrevModel; // 64 bytes — previous-frame model matrix for motion vectors
    };

    // Per-vertex data for trail quad rendering.
    // NOTE: PascalCase fields are intentional — this struct maps directly to GPU vertex attributes.
    struct TrailVertex
    {
        glm::vec3 Position;
        glm::vec4 Color;
        glm::vec2 TexCoord;
        int EntityID;
    };

    // Soft particle parameters for depth fade
    struct SoftParticleParams
    {
        bool Enabled = false;
        f32 Distance = 1.0f;
        RHI::ResourceHandle DepthTextureID{};
        f32 NearClip = 0.1f;
        f32 FarClip = 1000.0f;
        glm::vec2 ViewportSize = { 1280.0f, 720.0f };
    };

    // The previous frame's camera of the view a batch is drawn into: what the
    // particles' camera motion is measured against in that view's velocity
    // target. World space and unjittered, with that frame's jitter beside it
    // in velocity units.
    struct ParticleCameraHistory
    {
        glm::mat4 PrevViewProjection{ 1.0f };
        glm::vec2 PrevJitterUV{ 0.0f };
    };

    // Instanced particle batch renderer with GPU-side billboarding
    class ParticleBatchRenderer
    {
      public:
        static void Init();
        static void Shutdown();

        // The history of the frame's main view, for a batch drawn into it.
        // Meaningful inside a render-graph pass of a 3D frame (the particle
        // pass callback); the dispatcher holds the view the frame installed.
        [[nodiscard]] static ParticleCameraHistory MainViewHistory();

        // Begin a new batch with camera data for GPU billboarding. `history`
        // is the previous camera the batch's velocity is measured against;
        // null means the batch has none and writes no camera motion.
        static void BeginBatch(const EditorCamera& camera, const ParticleCameraHistory* history = nullptr);
        static void BeginBatch(const Camera& camera, const glm::mat4& cameraTransform,
                               const ParticleCameraHistory* history = nullptr);

        // Set soft particle parameters (call after BeginBatch, before Submit)
        static void SetSoftParticleParams(const SoftParticleParams& params);

        // Submit a billboard particle. `prevPosition`, `prevSize` and `prevRotation`
        // are the last-frame snapshot used to reconstruct the previous-frame quad
        // basis for RT3 velocity (TAA reprojection of rotating / scaling particles).
        static void Submit(const glm::vec3& position, f32 size, f32 rotation,
                           const glm::vec4& color, const glm::vec4& uvRect,
                           int entityID, const glm::vec3& prevPosition,
                           f32 prevSize, f32 prevRotation);

        // Submit a stretched billboard particle (prev snapshot as above).
        static void SubmitStretched(const glm::vec3& position, f32 size,
                                    const glm::vec3& velocity, f32 stretchFactor,
                                    const glm::vec4& color, const glm::vec4& uvRect,
                                    int entityID, const glm::vec3& prevPosition,
                                    f32 prevSize, f32 prevRotation);

        // Set texture for upcoming submissions (flushes if texture changes)
        static void SetTexture(const Ref<Texture2D>& texture);

        // End batch, flush remaining instances
        static void EndBatch();

        // Render mesh particles (standalone call, not part of billboard batching)
        static void RenderMeshParticles(const Ref<Mesh>& mesh,
                                        std::span<const MeshParticleInstance> instances,
                                        const Ref<Texture2D>& texture);

        // Submit a trail quad (4 vertices with positions, colors, UVs)
        static void SubmitTrailQuad(std::span<const glm::vec3, 4> positions,
                                    std::span<const glm::vec4, 4> colors,
                                    std::span<const glm::vec2, 4> texCoords,
                                    int entityID);

        // Set texture for trail rendering (call before SubmitTrailQuad)
        static void SetTrailTexture(const Ref<Texture2D>& texture);

        // Flush pending trail quads
        static void FlushTrails();

        // Render GPU particles using indirect draw (SSBO-based, no CPU instance data).
        // `streakSeconds`: each is drawn as long as the way it came in that time, and as much fainter; 0 as it is.
        static void RenderGPUBillboards(GPUParticleSystem& gpuSystem,
                                        const Ref<Texture2D>& texture,
                                        f32 streakSeconds = 0.0f);

        struct Statistics
        {
            u32 DrawCalls = 0;
            u32 InstanceCount = 0;
        };
        static void ResetStats();
        [[nodiscard]] static Statistics GetStats();

        // Flush pending instances (draw call) without ending the batch.
        // Call before GL state changes (blend mode) that affect rendering.
        static void Flush();

        // Enable the weighted-blended OIT shader variant for the
        // rest of the frame. ParticleRenderPass toggles this on when the
        // OIT path is active, and off before returning so the normal
        // alpha-blended shader is used when OIT is disabled.
        static void SetOITMode(bool enabled);
        [[nodiscard]] static bool IsOITMode();

        // The draw declarations of a particle replay into `targets` (issue
        // #1669): the billboard, mesh, trail and GPU-billboard programs, in
        // their weighted-blended OIT variants when `oit` is set. Called by
        // ParticleRenderPass::Setup, which knows the target; this class owns
        // the shaders.
        static void DeclareDraws(RGBuilder& builder, const DrawTargetSignature& targets, bool oit);

      private:
        static void StartNewBatch();
    };
} // namespace OloEngine
