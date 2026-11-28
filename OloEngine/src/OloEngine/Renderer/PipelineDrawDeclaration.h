#pragma once

// Pass draw declarations: which shaders a render pass draws with, into which
// targets (issue #1669).
//
// WHY. A Vulkan pipeline is keyed by the shader AND the targets it draws into
// (attachment formats, sample count, tessellation patch size). Before this
// header the complete key existed only at the draw, so a pipeline could be
// requested ahead of its first draw only if some earlier session had drawn it
// and recorded it (PipelineManifest). A material new to the project, or a
// configuration nobody had selected yet (MSAA, a render path, a quality tier),
// was created at its first draw: a counted `neverRequested` hitch.
//
// WHAT A PASS SAYS. In Setup(), beside the framebuffer write it already
// declares, a pass names its draws through RGBuilder:
//
//   builder.DeclareDraw(output, m_Shader);                    // a shader the pass owns
//   builder.DeclareContentDraws(sceneTarget, DrawContentLane::Geometry);
//                                                             // whatever shader content submits to a stream
//
// The target's formats and sample count come from the framebuffer the handle
// names, so the declaration cannot disagree with what the graph allocates.
//
// WHAT CONTENT SAYS. A shader chosen by content (a material's own shader, a
// shader graph, the engine's PBR / terrain / foliage / water programs) is
// noted when its draw is submitted to a render stream
// (Renderer3D::SubmitRenderStreamPacket). The stream is the LANE; every pass
// that replays that stream with the submitted program declares the lane with
// its own targets, and the backend crosses the two. Nothing is derived from
// history.
//
// Backend-neutral: formats are the engine's framebuffer formats. A backend
// without pipeline objects (OpenGL) ignores all of it.

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/RHI/RHITypes.h"
#include "OloEngine/Renderer/Shader.h"

#include <array>
#include <initializer_list>
#include <span>
#include <string>
#include <utility>

namespace OloEngine
{
    // The render-target half of a pipeline key, in engine terms.
    struct DrawTargetSignature
    {
        static constexpr u32 kMaxColorAttachments = 8;

        u32 ColorCount = 0;
        // Fragment output location i writes ColorFormats[i]; None is a location
        // with no attachment behind it (a draw-buffer list that skips one).
        std::array<FramebufferTextureFormat, kMaxColorAttachments> ColorFormats{};
        // Set instead of ColorFormats[i] when location i is a texture attached
        // by handle to a framebuffer built from raw handles (RenderCommand::
        // AttachFramebufferColorTexture: the virtual shadow map's raster
        // scope). Its format is one no framebuffer format names, so the
        // backend reads it from the texture.
        std::array<RHI::ResourceHandle, kMaxColorAttachments> ColorTextures{};
        FramebufferTextureFormat DepthFormat = FramebufferTextureFormat::None;
        // Set instead of DepthFormat when the depth attachment is a layer of a
        // texture the framebuffer does not own (the shadow cascade array, the
        // local-light atlas): the backend reads that texture's format, which no
        // framebuffer format names.
        RHI::ResourceHandle DepthTexture{};
        u32 Samples = 1;
        // The swapchain image: one colour attachment whose format only the
        // backend knows. ColorCount / ColorFormats are ignored.
        bool Backbuffer = false;

        [[nodiscard]] auto operator==(const DrawTargetSignature&) const -> bool = default;

        // The signature a draw into a framebuffer of `spec` has when no
        // draw-buffer list is set: every colour attachment in order, the depth
        // attachment if there is one.
        [[nodiscard]] static DrawTargetSignature FromSpecification(const FramebufferSpecification& spec)
        {
            DrawTargetSignature signature;
            signature.Samples = spec.Samples > 1u ? spec.Samples : 1u;
            if (spec.SwapChainTarget)
            {
                signature.Backbuffer = true;
                return signature;
            }
            for (const FramebufferTextureSpecification& attachment : spec.Attachments.Attachments)
            {
                const FramebufferTextureFormat format = attachment.TextureFormat;
                if (format == FramebufferTextureFormat::None)
                    continue;
                if (IsDepthFormat(format))
                    signature.DepthFormat = format;
                else if (signature.ColorCount < kMaxColorAttachments)
                    signature.ColorFormats[signature.ColorCount++] = format;
            }
            return signature;
        }

        [[nodiscard]] static DrawTargetSignature ForBackbuffer()
        {
            DrawTargetSignature signature;
            signature.Backbuffer = true;
            return signature;
        }

        // One colour attachment, a texture attached by handle; no depth.
        [[nodiscard]] static DrawTargetSignature ForColorTexture(const RHI::ResourceHandle texture)
        {
            DrawTargetSignature signature;
            signature.ColorCount = 1;
            signature.ColorTextures[0] = texture;
            return signature;
        }

        // The signature under a draw-buffer list (RGCommandContext::SetDrawBuffers):
        // output location i writes attachment `drawBuffers[i]`. An index past
        // the attachments, or RHI::NoAttachment, is a location with nothing
        // behind it. An empty list is the identity and returns *this.
        [[nodiscard]] DrawTargetSignature WithDrawBuffers(std::span<const u32> drawBuffers) const
        {
            if (drawBuffers.empty() || Backbuffer)
                return *this;
            DrawTargetSignature selected = *this;
            selected.ColorFormats = {};
            selected.ColorTextures = {};
            selected.ColorCount = static_cast<u32>(drawBuffers.size() < kMaxColorAttachments ? drawBuffers.size()
                                                                                              : kMaxColorAttachments);
            for (u32 i = 0; i < selected.ColorCount; ++i)
            {
                const u32 attachment = drawBuffers[i];
                if (attachment < ColorCount)
                {
                    selected.ColorFormats[i] = ColorFormats[attachment];
                    selected.ColorTextures[i] = ColorTextures[attachment];
                }
            }
            return selected;
        }
        [[nodiscard]] DrawTargetSignature WithDrawBuffers(std::initializer_list<u32> drawBuffers) const
        {
            return WithDrawBuffers(std::span<const u32>(drawBuffers.begin(), drawBuffers.size()));
        }

        // No colour output at all (a depth-only draw into this target).
        [[nodiscard]] DrawTargetSignature DepthOnly() const
        {
            DrawTargetSignature depthOnly = *this;
            depthOnly.ColorCount = 0;
            depthOnly.ColorFormats = {};
            depthOnly.ColorTextures = {};
            return depthOnly;
        }

        [[nodiscard]] DrawTargetSignature WithoutDepth() const
        {
            DrawTargetSignature colourOnly = *this;
            colourOnly.DepthFormat = FramebufferTextureFormat::None;
            colourOnly.DepthTexture = {};
            return colourOnly;
        }

        // The depth attachment replaced by a layer of `texture`
        // (Framebuffer::AttachDepthTextureArrayLayer).
        [[nodiscard]] DrawTargetSignature WithDepthTexture(const RHI::ResourceHandle texture) const
        {
            DrawTargetSignature layered = *this;
            layered.DepthFormat = FramebufferTextureFormat::None;
            layered.DepthTexture = texture;
            return layered;
        }

        [[nodiscard]] static constexpr bool IsDepthFormat(const FramebufferTextureFormat format)
        {
            return format == FramebufferTextureFormat::DEPTH24STENCIL8 ||
                   format == FramebufferTextureFormat::DEPTH_COMPONENT32F;
        }

        // "RGBA16F,R32I|D24S8 x4": for logs and test failures.
        [[nodiscard]] std::string Describe() const;
    };

    // A render stream content submits draws to, as a bit. A pass that replays
    // a stream with the SUBMITTED program declares the lane with its targets;
    // a pass that swaps the program (the depth prepass, the water depth
    // capture) declares the shaders it swaps in instead. (The depth prepass
    // and the colour pass share one framebuffer, and a colour mask is dynamic
    // state, so a program the prepass does NOT swap needs no second lane: it
    // is drawn into the same targets in both.)
    //
    // The first seven bits are `1 << RenderStreamType`, in that enum's order;
    // Renderer3D::LaneOfStream is the one conversion.
    enum class DrawContentLane : u32
    {
        None = 0,
        Geometry = 1u << 0u,
        ForwardOverlay = 1u << 1u,
        Foliage = 1u << 2u,
        Water = 1u << 3u,
        Decal = 1u << 4u,
        GPUOcclusion = 1u << 5u,
        DebugOverlay = 1u << 6u,
        // Not a render stream: a depth program content hands the shadow pass
        // with its caster (a foliage layer's depth shader, which the layer's
        // renderer owns). Noted by Renderer3D::AddFoliageShadowCaster.
        ShadowCaster = 1u << 7u,
    };

    [[nodiscard]] constexpr DrawContentLane operator|(const DrawContentLane lhs, const DrawContentLane rhs)
    {
        return static_cast<DrawContentLane>(std::to_underlying(lhs) | std::to_underlying(rhs));
    }
    [[nodiscard]] constexpr DrawContentLane operator&(const DrawContentLane lhs, const DrawContentLane rhs)
    {
        return static_cast<DrawContentLane>(std::to_underlying(lhs) & std::to_underlying(rhs));
    }
    [[nodiscard]] constexpr bool HasAnyLane(const DrawContentLane lanes, const DrawContentLane query)
    {
        return (std::to_underlying(lanes) & std::to_underlying(query)) != 0u;
    }
    [[nodiscard]] const char* ToString(DrawContentLane lane);

    // The kind of mesh content a pass-owned shader is drawn FOR (issue #1651).
    // A mesh component draws with its own material program in the main pass
    // and with pass-owned programs elsewhere (shadow casters, the depth
    // prepass). Tagging those declarations lets the readiness gate ask "is
    // every pipeline a static (or skinned) mesh needs this frame created?"
    // without mirroring each pass's choice.
    enum class DrawContentKind : u8
    {
        None = 0,
        StaticMesh = 1u << 0u,
        SkinnedMesh = 1u << 1u,
        AnyMesh = StaticMesh | SkinnedMesh,
    };

    [[nodiscard]] constexpr DrawContentKind operator|(const DrawContentKind lhs, const DrawContentKind rhs)
    {
        return static_cast<DrawContentKind>(std::to_underlying(lhs) | std::to_underlying(rhs));
    }
    [[nodiscard]] constexpr bool HasAnyKind(const DrawContentKind kinds, const DrawContentKind query)
    {
        return (std::to_underlying(kinds) & std::to_underlying(query)) != 0u;
    }

    // One declared draw. Exactly one of Program and Lane is set.
    struct PipelineDrawDeclaration
    {
        FString Pass;                                    ///< The declaring pass (or the system, outside the graph).
        Ref<Shader> Program;                             ///< A shader the declarer owns.
        DrawContentLane Lane = DrawContentLane::None;    ///< Or: whatever content submits to this lane.
        DrawContentKind Content = DrawContentKind::None; ///< With Program: the mesh content it is drawn for.
        DrawTargetSignature Targets;
        u32 PatchControlPoints = 0; ///< The recorded patch size; ignored for a shader without tessellation stages.
    };

    template<>
    struct TIsTriviallyRelocatable<PipelineDrawDeclaration>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(PipelineDrawDeclaration::Pass)> &&
                                      TIsTriviallyRelocatable_V<decltype(PipelineDrawDeclaration::Program)> &&
                                      TIsTriviallyRelocatable_V<decltype(PipelineDrawDeclaration::Lane)> &&
                                      TIsTriviallyRelocatable_V<decltype(PipelineDrawDeclaration::Content)> &&
                                      TIsTriviallyRelocatable_V<decltype(PipelineDrawDeclaration::Targets)> &&
                                      TIsTriviallyRelocatable_V<decltype(PipelineDrawDeclaration::PatchControlPoints)>;
    };

    // A stable digest of a declaration list (program identity, lane, targets,
    // patch size; not the pass names), so a publisher can tell an unchanged
    // set from a changed one without comparing element by element.
    [[nodiscard]] u64 HashDrawDeclarations(std::span<const PipelineDrawDeclaration> draws);

    // Whether the pipelines content needs are created (issue #1651).
    enum class PipelineContentState : u8
    {
        Ready,     ///< Every pipeline is created, or the backend has no pipeline objects.
        Compiling, ///< At least one is requested and not created yet.
        Unknown,   ///< The backend holds no request for it: its draw creates it synchronously, counted.
    };

    // What a draw whose pipeline is requested but still compiling does.
    enum class PipelineNotReadyPolicy : u8
    {
        CreateSynchronously, ///< The draw creates or waits for it (the editor's default).
        SkipComponent,       ///< The whole mesh component is skipped this frame (a packaged runtime's default).
    };
} // namespace OloEngine
