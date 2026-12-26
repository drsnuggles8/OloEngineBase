#pragma once

#include "OloEngine/Renderer/RHI/RHITypes.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/LightCulling/LightGrid.h"
#include "OloEngine/Renderer/LightCulling/LightCullingBuffer.h"
#include "OloEngine/Renderer/LightCulling/LightCullingPass.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include <glm/glm.hpp>
#include <span>
#include <array>

namespace OloEngine
{
    class Shader;

    // @brief Forward+ rendering mode
    enum class ForwardPlusMode : u8
    {
        Auto,   // Use Forward+ when light count exceeds threshold
        Always, // Always use Forward+ (even with few lights)
        Never   // Disabled — always use simple forward
    };

    // @brief High-level clustered (froxel) Forward+ integration for
    // SceneRenderPass (issue #435).
    //
    // Owns the LightGrid, LightCullingBuffer, and LightCullingPass. The
    // compute shader culls lights into a fixed 3D froxel cluster grid
    // (screen tiles × exponential depth slices). Call SetLights() with the
    // scene-gathered light vectors to upload them into SSBOs, then
    // DispatchCulling() after the optional depth prepass, and BindForShading()
    // before the color pass. A missing depth input selects the fixed-grid
    // fallback.
    class TiledForwardPlus
    {
      public:
        TiledForwardPlus() = default;
        ~TiledForwardPlus() = default;
        TiledForwardPlus(const TiledForwardPlus&) = delete;
        TiledForwardPlus& operator=(const TiledForwardPlus&) = delete;
        TiledForwardPlus(TiledForwardPlus&&) = delete;
        TiledForwardPlus& operator=(TiledForwardPlus&&) = delete;

        void Initialize(u32 screenWidth, u32 screenHeight);
        void Shutdown();
        void Resize(u32 screenWidth, u32 screenHeight);

        // Upload pre-gathered point/spot/sphere lights (packed by the scene
        // during its single light pass in Scene::ProcessScene3DSharedLogic)
        // into the cull SSBOs and decide whether Forward+ runs this frame.
        void SetLights(std::span<const GPUPointLight> pointLights,
                       std::span<const GPUSpotLight> spotLights,
                       std::span<const GPUSphereAreaLight> sphereAreaLights);

        // Dispatch the clustered light culling compute pass. The camera
        // near/far planes for the depth-slice mapping are extracted from the
        // projection matrix. A valid depth-prepass texture enables 2.5D tile
        // occupancy + active-cluster compaction; otherwise the fixed grid runs.
        void DispatchCulling(const glm::mat4& viewMatrix,
                             const glm::mat4& projectionMatrix,
                             RHI::ResourceHandle sceneDepth,
                             const ClusteredLighting::DepthAwareFrameInputs& depthAwareInputs);

        // Bind light grid + light data SSBOs for the forward color pass
        void BindForShading();

        struct ShadingSnapshot
        {
            UBOStructures::ForwardPlusUBO Parameters{};
            std::array<Ref<StorageBuffer>, 5> Buffers;
        };
        // Caller snapshot for a prepared pass; recording only binds these
        // immutable resources and a pass-owned copy of Parameters.
        [[nodiscard]] ShadingSnapshot CaptureShadingBindings() const;

        // Unbind after color pass
        void UnbindAfterShading() const;

        // Upload UBO with Enabled=0 (called by shared scene-resource rebinding as baseline)
        void UploadDisabledUBO();

        // Publish the light and grid SSBOs (bindings 9-12, 18) without touching
        // the UBO. BindForShading does this every frame; the shared scene-
        // resource rebinding does it too, because a pass that REPLAYS a
        // ForwardPlusCommon.glsl shader after ScenePass (planar reflection)
        // otherwise finds the slots empty: an active frame's UnbindAfterShading
        // releases them, and a GPUScene table reallocation at 9/10 displaces
        // and then unbinds whatever held them (issue #1487).
        void PublishBuffers() const;

        // The light clusters are those of the scene last culled. Until the next world's first
        // culling there are none, and the shading parameters say so (Renderer3D::ResetSceneState).
        void DropWorldLights()
        {
            m_ActiveThisFrame = false;
        }

        // Should Forward+ be active this frame?
        [[nodiscard]] bool ShouldUseForwardPlus() const;

        // Configuration
        void SetMode(ForwardPlusMode mode)
        {
            m_Mode = mode;
        }
        [[nodiscard]] ForwardPlusMode GetMode() const
        {
            return m_Mode;
        }

        // The upgrade threshold must be >= 1 so the strict `down < up` invariant
        // (enforced in SetLightCountThresholdDown and consumed by
        // TiledForwardPlus::SetLights) can be satisfied.
        void SetLightCountThreshold(u32 threshold)
        {
            m_LightCountThreshold = threshold > 0 ? threshold : 1u;
            // Preserve invariant: down-threshold must stay strictly below the upgrade threshold.
            if (m_LightCountThresholdDown >= m_LightCountThreshold)
                m_LightCountThresholdDown = m_LightCountThreshold - 1;
        }
        // Lower bound for Auto-mode hysteresis. Once Forward+ is active it
        // stays active until total light count falls to/below this value,
        // avoiding per-frame path-flip when counts oscillate near the
        // upgrade threshold. Must be < SetLightCountThreshold to produce
        // any hysteresis; callers should clamp.
        void SetLightCountThresholdDown(u32 threshold)
        {
            // Treat a zero up-threshold as 1 so `up - 1` never underflows and the
            // strict `down < up` invariant always has a representable value.
            const u32 effectiveUp = m_LightCountThreshold > 0 ? m_LightCountThreshold : 1u;
            const u32 maxAllowed = effectiveUp - 1;
            m_LightCountThresholdDown = threshold < maxAllowed ? threshold : maxAllowed;
        }

        // Debug
        void SetDebugVisualization(bool enabled)
        {
            m_DebugVisualization = enabled;
        }
        [[nodiscard]] bool IsDebugVisualization() const
        {
            return m_DebugVisualization;
        }
        void RenderDebugOverlay(RHI::ResourceHandle fullscreenQuadVAO, const Ref<Shader>& debugShader) const;

        // Stats
        [[nodiscard]] u32 GetPointLightCount() const
        {
            return m_LightBuffer.GetPointLightCount();
        }
        [[nodiscard]] u32 GetSpotLightCount() const
        {
            return m_LightBuffer.GetSpotLightCount();
        }
        [[nodiscard]] u32 GetTotalLightCount() const
        {
            return m_LightBuffer.GetPointLightCount() + m_LightBuffer.GetSpotLightCount();
        }
        [[nodiscard]] u32 GetClusterCountX() const
        {
            return m_LightGrid.GetClusterCountX();
        }
        [[nodiscard]] u32 GetClusterCountY() const
        {
            return m_LightGrid.GetClusterCountY();
        }
        [[nodiscard]] u32 GetClusterCountZ() const
        {
            return m_LightGrid.GetClusterCountZ();
        }
        [[nodiscard]] bool IsInitialized() const
        {
            return m_Initialized;
        }
        [[nodiscard]] bool IsActive() const
        {
            return m_ActiveThisFrame;
        }
        [[nodiscard]] bool WasLastCullingDepthAware() const
        {
            return m_CullingPass.WasLastDispatchDepthAware();
        }
        [[nodiscard]] u64 GetLastCullingFrameIndex() const
        {
            return m_LastCullingFrameIndex;
        }

        // Camera clip planes captured by the last DispatchCulling; consumed by
        // BindForShading's UBO upload and by the froxel-fog pass, which
        // resolves cluster indices for froxel centres with the same mapping.
        [[nodiscard]] f32 GetNearPlane() const
        {
            return m_NearPlane;
        }
        [[nodiscard]] f32 GetFarPlane() const
        {
            return m_FarPlane;
        }

        // Access grid for debug visualization
        [[nodiscard]] const LightGrid& GetLightGrid() const
        {
            return m_LightGrid;
        }

      private:
        [[nodiscard]] UBOStructures::ForwardPlusUBO GetShadingParameters() const;

        LightGrid m_LightGrid;
        LightCullingBuffer m_LightBuffer;
        LightCullingPass m_CullingPass;
        Ref<UniformBuffer> m_ForwardPlusUBO;

        ForwardPlusMode m_Mode = ForwardPlusMode::Auto;
        u32 m_LightCountThreshold = 8;
        u32 m_LightCountThresholdDown = 4; // Hysteresis floor for Auto mode
        f32 m_NearPlane = 0.1f;
        f32 m_FarPlane = 1000.0f;
        bool m_DebugVisualization = false;
        bool m_Initialized = false;
        bool m_ActiveThisFrame = false;
        u64 m_LastCullingFrameIndex = 0;

        LightGridConfig m_GridConfig;
    };
} // namespace OloEngine
