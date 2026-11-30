#pragma once

#include "OloEngine/Renderer/RHI/RHITypes.h"
// For RHI::HeapSlotLifetime, named by GetHZBLifetime() below.
#include "OloEngine/Renderer/RHI/RHIResources.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Renderer/UniformBuffer.h"

#include <glm/vec2.hpp>

#include <cmath>

namespace OloEngine
{
    // @brief Generates a Hierarchical Z-Buffer (HZB) depth pyramid via compute.
    //
    // Creates a power-of-2 R32F texture with a full mip chain from the scene
    // depth buffer.  Each mip stores either the max (farthest) or the min
    // (nearest) depth of a 2x2 quad from the parent level, selected by
    // SetReduceMode():
    //   * Max — conservative occlusion queries (GTAO horizon integration).
    //   * Min — front-to-back hierarchical-Z SSR traversal (#284), where each
    //     coarse cell's nearest surface tells the ray whether the whole cell can
    //     be skipped.
    //
    // Dispatch pattern: 4 mips per dispatch via shared memory reduction,
    // iterating until all mips are generated.
    class HZBGenerator
    {
      public:
        // Per-quad reduction operator. Must match u_ReduceOp in HZB.comp.
        enum class ReduceMode : i32
        {
            Max = 0, // Farthest surface — GTAO occlusion.
            Min = 1, // Nearest surface — HiZ SSR traversal.
        };

        // Power-of-2 HZB texture dimensions + full-mip-chain count + the
        // viewport→HZB UV scale derived from a viewport size. Single source of
        // truth shared by Resize() and any consumer (e.g. the SSR UBO upload)
        // that must agree on the same numbers without owning the generator.
        struct Dimensions
        {
            u32 Width = 0;
            u32 Height = 0;
            u32 MipCount = 0;
            glm::vec2 UVFactor{ 1.0f };
        };
        [[nodiscard]] static Dimensions ComputeDimensions(u32 viewportWidth, u32 viewportHeight);

        HZBGenerator() = default;
        ~HZBGenerator() = default;
        // Move-only. A copy would be a second owner of the pyramid, the shader
        // and the parameter block, and the source of a move must end up owning
        // none of them: a scene view's generator travels with the view's state
        // when the view is parked (ADR 0026), and a copy left behind there kept
        // the pyramid alive past Renderer3D::Shutdown.
        HZBGenerator(HZBGenerator&&) noexcept = default;
        HZBGenerator& operator=(HZBGenerator&&) noexcept = default;
        HZBGenerator(const HZBGenerator&) = delete;
        HZBGenerator& operator=(const HZBGenerator&) = delete;

        void Initialize();
        void Shutdown();
        void Reload();

        // Resize the HZB texture to match the viewport.
        // Internally computes the next power-of-2 dimensions.
        void Resize(u32 viewportWidth, u32 viewportHeight);

        // Generate the HZB from a scene depth texture.
        void Generate(RHI::ResourceHandle sceneDepthTexture);

        // The source's rendered extent in texels, (0, 0) for the whole source.
        // Under a dynamic render scale the frame fills only the [0, render)
        // corner of the depth texture: the mip-0 copy clamps to this extent,
        // so the margin repeats the frame's edge depth and no coarse mip
        // reduces unrendered depth into an edge texel (#1537).
        void SetSourceExtent(u32 width, u32 height)
        {
            m_SourceExtentWidth = width;
            m_SourceExtentHeight = height;
        }

        // The rendered corner of a storage-sized source, from the render scale's
        // bounds (render / storage per axis, RenderGraph::GetRenderScaleBounds).
        // Rounding storage * bounds gives back the integer extent the graph
        // floored the scale to (RenderGraph::GetRenderWidth/Height), for every
        // storage size and scale (HZBSourceExtent.*), so the pyramid's corner
        // is the G-Buffer's active viewport to the texel (#1822).
        [[nodiscard]] static glm::uvec2 RenderedSourceExtent(u32 storageWidth, u32 storageHeight, glm::vec2 bounds)
        {
            return { static_cast<u32>(std::lround(static_cast<f32>(storageWidth) * bounds.x)),
                     static_cast<u32>(std::lround(static_cast<f32>(storageHeight) * bounds.y)) };
        }

        // Bind a transient/external HZB texture for the current frame.
        // When valid, Generate() writes into this texture instead of m_HZBTexture.
        void SetExternalHZBTexture(RHI::ResourceHandle texture, u32 mipCount = 0);
        void ClearExternalHZBTexture();

        // Select the per-quad reduction operator. Defaults to Max (GTAO). SSR
        // sets Min so each cell stores its nearest surface. Cheap; safe to call
        // once after Initialize().
        void SetReduceMode(ReduceMode mode)
        {
            m_ReduceMode = mode;
        }
        [[nodiscard]] ReduceMode GetReduceMode() const
        {
            return m_ReduceMode;
        }

        [[nodiscard]] bool IsValid() const;
        // Whether this generator holds any GPU object at all: the pyramid, the
        // compute shader or the parameter block. False after Shutdown and for a
        // moved-from generator.
        [[nodiscard]] bool HoldsAnyResource() const
        {
            return m_HZBShader != nullptr || m_ParamsUBO != nullptr || m_HZBTexture != nullptr;
        }

        // Access the HZB texture (for binding by GTAO / SSR).
        [[nodiscard]] RHI::ResourceHandle GetHZBTexture() const;

        // THE LIFETIME FOLLOWS THE RESOURCE, NOT THE SLOT. GetHZBTexture may
        // return this generator's own pyramid (Persistent, memoisable) or an
        // EXTERNALLY supplied one, which comes from the render graph's transient
        // pool — and a Persistent view of a pooled target memoises an offset onto
        // an object the planner may reassign next frame, so the cached binding
        // then points at whatever took its place. Every consumer must ask rather
        // than assume (issue #691).
        [[nodiscard]] auto GetHZBLifetime() const -> RHI::HeapSlotLifetime
        {
            return m_ExternalHZBTexture.IsValid() ? RHI::HeapSlotLifetime::FrameTransient
                                                  : RHI::HeapSlotLifetime::Persistent;
        }
        [[nodiscard]] u32 GetMipCount() const;

        // THE PYRAMID'S SAMPLER, stated rather than inherited (issue #1503):
        // trilinear, clamp-to-edge. Inherited, it was Repeat, and on GL it had
        // no mip filter at all (a chain written by compute never counts as
        // mipmapped), so a textureLod read level 0 whatever LOD it asked for.
        // Generate() puts it on the texture OBJECT once per texture instance,
        // before its first bind (GL's slot path samples with that, and a
        // bindless handle freezes it); every bind that samples the pyramid
        // passes the same desc for Vulkan and the heap paths.
        [[nodiscard]] static const RHI::SamplerDesc& SamplingDesc();
        [[nodiscard]] u32 GetHZBWidth() const
        {
            return m_HZBWidth;
        }
        [[nodiscard]] u32 GetHZBHeight() const
        {
            return m_HZBHeight;
        }

        // UV factor to map viewport coordinates to HZB coordinates:
        // hzbUV = screenUV * UVFactor
        [[nodiscard]] glm::vec2 GetUVFactor() const
        {
            return m_UVFactor;
        }

        // FRAME uv -> pyramid uv for the depth the pyramid was last generated
        // from: that depth's rendered extent (SetSourceExtent, or the whole
        // source) over the pyramid's size. A reader of the pyramid maps through
        // this rather than through the render scale's current bounds, so a scale
        // change between the generate and the read (Renderer3D::SetRenderScale,
        // an upscale preset holding the scale, a frozen culling camera) still
        // addresses the corner the depth is actually in (#1822).
        [[nodiscard]] glm::vec2 GetGeneratedUVFactor() const
        {
            return m_GeneratedUVFactor;
        }

      private:
        [[nodiscard]] static u32 NextPowerOfTwo(u32 v);
        void DispatchMipBatch(u32 startMip, u32 mipCount, RHI::ResourceHandle sceneDepthTexture);

        Ref<ComputeShader> m_HZBShader;
        // Per-batch params block (the former bare uniforms — no-op Set* on
        // the Vulkan route, issue #691); lazily created at first Generate.
        Ref<UniformBuffer> m_ParamsUBO;
        Ref<Texture2D> m_HZBTexture;
        ReduceMode m_ReduceMode = ReduceMode::Max;
        RHI::ResourceHandle m_ExternalHZBTexture{};
        u32 m_ExternalMipCount = 0;
        // The texture SamplingDesc() was last stated on: a new texture (a
        // resize, or a different pooled object) gets it once, not every frame.
        RHI::ResourceHandle m_SamplingStatedFor{};

        u32 m_HZBWidth = 0;
        u32 m_HZBHeight = 0;
        u32 m_MipCount = 0;
        glm::vec2 m_UVFactor{ 1.0f };
        u32 m_ViewportWidth = 0;
        u32 m_ViewportHeight = 0;
        u32 m_SourceExtentWidth = 0;
        u32 m_SourceExtentHeight = 0;
        glm::vec2 m_GeneratedUVFactor{ 1.0f };
    };
} // namespace OloEngine
