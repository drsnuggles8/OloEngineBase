#include "OloEnginePCH.h"
#include "Platform/OpenGL/OpenGLFramebuffer.h"
#include "Platform/OpenGL/OpenGLUtilities.h"
#include "OloEngine/Renderer/Commands/FrameResourceManager.h"
#include "OloEngine/Renderer/RHI/RHIDescriptorHeap.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/ShaderLibrary.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"
#include "OloEngine/Renderer/Debug/RendererMemoryFormat.h"
#include "OloEngine/Renderer/Debug/GPUResourceInspector.h"

#include <glm/gtc/type_ptr.hpp>
#include <utility>

namespace OloEngine
{
    constexpr u32 s_MaxFramebufferSize = 8192;

    // Static member definitions for shared resources
    Ref<Shader> OpenGLFramebuffer::s_PostProcessShader = nullptr;
    std::once_flag OpenGLFramebuffer::s_InitOnceFlag;

    void OpenGLFramebuffer::InitSharedResources()
    {
        // Legacy monolithic post-processing resources no longer needed — post-processing is handled by dynamic standalone passes
    }

    void OpenGLFramebuffer::ShutdownSharedResources()
    {
        s_PostProcessShader.Reset();
    }

    OpenGLFramebuffer::OpenGLFramebuffer(FramebufferSpecification specification)
        : m_Specification(std::move(specification))
    {
        OLO_PROFILE_FUNCTION();

        for (const auto& spec : m_Specification.Attachments.Attachments)
        {
            if (!Utils::IsDepthFormat(spec.TextureFormat))
            {
                m_ColorAttachmentSpecifications.Emplace(spec);
            }
            else
            {
                m_DepthAttachmentSpecification = spec;
            }
        }

        Invalidate();
    }
    OpenGLFramebuffer::~OpenGLFramebuffer()
    {
        // The attachments stay resident until the deferred delete below runs: counted as
        // retiring until then (#1342).
        const u64 retireTicket = OLO_TRACK_RETIRE(this);

        // Unregister from GPU Resource Inspector
        GPUResourceInspector::GetInstance().UnregisterResource(m_RendererID);

        // DESTRUCTION NEEDS THE SAME RETIRE AS RESIZE — see Invalidate() for the
        // full reasoning. It was missed here because the resize path is the one
        // that produced a visible bug (a flickering viewport, a crash on
        // maximise), while this path only surfaces at shutdown as a single
        // `GL_INVALID_OPERATION ... Not a valid texture` when the heap releases a
        // handle for an attachment that was already deleted. Same defect, quieter
        // symptom: a heap descriptor outliving the texture it describes.
        // A DESTRUCTOR IS IMPLICITLY noexcept, so anything thrown here calls
        // std::terminate. RetireResource takes the heap's mutex and touches
        // containers, either of which can throw — so the retire is guarded even
        // though it is not expected to fail in practice. Leaking a descriptor is
        // recoverable; taking the process down during teardown is not.
        try
        {
            for (const auto& handle : m_ColorAttachmentHandles)
            {
                RHI::DescriptorHeap::Get().RetireResource(handle.Get());
            }
            RHI::DescriptorHeap::Get().RetireResource(m_DepthAttachmentHandle.Get());
        }
        catch (const std::exception& e)
        {
            OLO_CORE_ERROR("[RHI/GL] Retiring framebuffer attachment descriptors threw during "
                           "destruction: {}. Descriptors leak for the rest of the process.",
                           e.what());
        }
        catch (...)
        {
            OLO_CORE_ERROR("[RHI/GL] Retiring framebuffer attachment descriptors threw during "
                           "destruction. Descriptors leak for the rest of the process.");
        }

        u32 fboId = m_RendererID;
        TArray<u32> colorIds(m_ColorAttachments);
        u32 depthId = m_DepthAttachment;
        FrameResourceManager::Get().SubmitForDeletion([fboId, colorIds = std::move(colorIds), depthId, retireTicket]()
                                                      {
            glDeleteFramebuffers(1, &fboId);
            if (!colorIds.IsEmpty())
                glDeleteTextures(static_cast<GLsizei>(colorIds.Num()), colorIds.GetData());
            glDeleteTextures(1, &depthId);
            OLO_TRACK_RELEASE_RETIRED(retireTicket); });
    }

    void OpenGLFramebuffer::Invalidate()
    {
        OLO_PROFILE_FUNCTION();

        if (m_RendererID)
        {
            // The old attachments and the new ones coexist until the deferred delete runs;
            // the old set is counted as retiring, so a resize reports its true peak (#1342).
            const u64 retireTicket = OLO_TRACK_RETIRE(this);

            // Unregister from GPU Resource Inspector for existing framebuffer
            GPUResourceInspector::GetInstance().UnregisterResource(m_RendererID);

            u32 oldFboId = m_RendererID;
            TArray<u32> oldColorIds(m_ColorAttachments);
            u32 oldDepthId = m_DepthAttachment;
            FrameResourceManager::Get().SubmitForDeletion([oldFboId, oldColorIds = std::move(oldColorIds), oldDepthId, retireTicket]()
                                                          {
                glDeleteFramebuffers(1, &oldFboId);
                if (!oldColorIds.IsEmpty())
                    glDeleteTextures(static_cast<GLsizei>(oldColorIds.Num()), oldColorIds.GetData());
                glDeleteTextures(1, &oldDepthId);
                OLO_TRACK_RELEASE_RETIRED(retireTicket); });

            m_ColorAttachments.Reset();
            m_DepthAttachment = 0;
            // Retire the attachment identities with their GL names. A resize
            // destroys the attachment textures outright (the FBO is recreated
            // too), so these are new objects — unlike a texture hot-reload,
            // where identity is deliberately preserved. Anything holding the
            // old handles must see them go stale rather than silently follow.
            // RETIRE THE HEAP'S VIEWS FIRST, while the handles still name
            // these objects. A bindless descriptor names the underlying GL
            // texture, so the deletion above dangles every view any pass holds
            // for these attachments — and `OffsetOf` cannot detect it, because
            // the VIEW's own generation has not moved (ADR 0011 amendment (22)).
            //
            // This is the site that made the gap visible: a resize recreates
            // every attachment, so with converted passes holding Persistent views
            // the next frame samples deleted textures. Sampling a dead bindless
            // handle is undefined behaviour rather than a black read — observed
            // as a flickering viewport and a hard crash when the window was
            // maximised.
            //
            // RetireResource, NOT InvalidateResource: the latter re-ACQUIRES a
            // descriptor, which makes the handle resident again on a texture that
            // is about to be deleted — and glDeleteTextures on a texture with a
            // resident handle is undefined, which is how the editor was exiting
            // silently on every maximise. Retire drops residency and poisons the
            // slot instead.
            //
            // Must run BEFORE the handles are cleared: views are matched by handle,
            // so a cleared handle finds nothing to retire.
            for (const auto& handle : m_ColorAttachmentHandles)
            {
                RHI::DescriptorHeap::Get().RetireResource(handle.Get());
            }
            RHI::DescriptorHeap::Get().RetireResource(m_DepthAttachmentHandle.Get());

            m_ColorAttachmentHandles.Reset();
            m_DepthAttachmentHandle.Reset();
        }

        glCreateFramebuffers(1, &m_RendererID);
        m_RHIHandle.Sync(RHI::ResourceKind::Framebuffer, m_RendererID, RHI::Backend::OpenGL);
        glBindFramebuffer(GL_FRAMEBUFFER, m_RendererID);

        const bool multisample = m_Specification.Samples > 1;

        // Attachments
        if (!m_ColorAttachmentSpecifications.IsEmpty())
        {
            m_ColorAttachments.SetNum(m_ColorAttachmentSpecifications.Num(), EAllowShrinking::No);
            auto colorAttachmentSize = m_ColorAttachments.Num();
            Utils::CreateTextures(multisample, static_cast<int>(colorAttachmentSize), m_ColorAttachments.GetData());

            m_ColorAttachmentHandles.SetNum(colorAttachmentSize, EAllowShrinking::No);
            for (sizet i = 0; i < colorAttachmentSize; ++i)
            {
                m_ColorAttachmentHandles[i].Sync(RHI::ResourceKind::Texture, m_ColorAttachments[i],
                                                 RHI::Backend::OpenGL);
                // NO Utils::BindTexture here (#797): the attachment setup is fully
                // DSA (glTextureStorage2D + glNamedFramebufferTexture), so binding
                // the new attachment to TEXTURE UNIT 0 was a vestige — and an
                // actively harmful one: it silently replaced whatever a caller had
                // published on unit 0. The IBL equirect bake published its HDR
                // pano there, then created its capture framebuffer, and every GL
                // environment bake sampled this framebuffer's depth attachment
                // (constant 1.0) instead — the blown-white sky in every
                // HDRI-environment scene.
                // TODO(olbu): Add more FramebufferTextureFormats in Framebuffer.h and here
                GLenum internalFormat = Utils::OloFBColorTextureFormatToGL(m_ColorAttachmentSpecifications[i].TextureFormat);
                Utils::AttachColorTexture(m_RendererID, m_ColorAttachments[i], static_cast<int>(m_Specification.Samples), internalFormat, static_cast<int>(m_Specification.Width), static_cast<int>(m_Specification.Height), static_cast<u32>(i));
            }
        }

        if (m_DepthAttachmentSpecification.TextureFormat != FramebufferTextureFormat::None)
        {
            Utils::CreateTextures(multisample, 1, &m_DepthAttachment);
            m_DepthAttachmentHandle.Sync(RHI::ResourceKind::Texture, m_DepthAttachment, RHI::Backend::OpenGL);
            // No Utils::BindTexture — same #797 rule as the color attachments above.
            GLenum format = Utils::OloFBDepthTextureFormatToGL(m_DepthAttachmentSpecification.TextureFormat);
            GLenum attachmentType = (m_DepthAttachmentSpecification.TextureFormat == FramebufferTextureFormat::DEPTH_COMPONENT32F)
                                        ? GL_DEPTH_ATTACHMENT
                                        : GL_DEPTH_STENCIL_ATTACHMENT;
            Utils::AttachDepthTexture(m_RendererID, m_DepthAttachment, static_cast<int>(m_Specification.Samples), format, attachmentType, static_cast<int>(m_Specification.Width), static_cast<int>(m_Specification.Height));
        }

        if (m_ColorAttachments.Num() > 1)
        {
            TArray<GLenum> colorBuffers;
            auto colorAttachmentSize = static_cast<int>(m_ColorAttachments.Num());
            for (int i = 0; i < colorAttachmentSize; ++i)
            {
                colorBuffers.Emplace(static_cast<u32>(GL_COLOR_ATTACHMENT0 + i));
            }

            glDrawBuffers(static_cast<GLsizei>(m_ColorAttachments.Num()), colorBuffers.GetData());
        }
        else if (m_ColorAttachments.IsEmpty())
        {
            // Only depth-pass
            glDrawBuffer(GL_NONE);
        }
        else
        {
            // No additional handling required.
        }
        OLO_CORE_ASSERT(glCheckNamedFramebufferStatus(m_RendererID, GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "Framebuffer is incomplete!");

        // Every attachment at its real format and the framebuffer's sample count (#1342).
        // This used to book 4 bytes per attachment at one sample: an RGBA32F MRT read a
        // quarter light and a 4x MSAA target a quarter again.
        const auto framebufferMemory = static_cast<sizet>(RendererMemoryFormat::FramebufferBytes(m_Specification).value_or(0));
        // Track GPU memory allocation
        OLO_TRACK_GPU_ALLOC(this,
                            framebufferMemory,
                            RendererMemoryTracker::ResourceType::Framebuffer,
                            "OpenGL Framebuffer");

        // Register with GPU Resource Inspector
        GPUResourceInspector::GetInstance().RegisterFramebuffer(m_RendererID, "OpenGL Framebuffer", "Framebuffer");

        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }

    void OpenGLFramebuffer::Bind()
    {
        glBindFramebuffer(GL_FRAMEBUFFER, m_RendererID);

        if (m_ColorAttachments.IsEmpty())
        {
            glDrawBuffer(GL_NONE);
        }
        else if (m_ColorAttachments.Num() == 1)
        {
            glDrawBuffer(GL_COLOR_ATTACHMENT0);
        }
        else
        {
            TArray<GLenum> colorBuffers;
            auto colorAttachmentCount = m_ColorAttachments.Num();
            colorBuffers.Reserve(colorAttachmentCount);
            for (sizet i = 0; i < colorAttachmentCount; ++i)
            {
                colorBuffers.Emplace(static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + i));
            }
            glDrawBuffers(static_cast<GLsizei>(colorBuffers.Num()), colorBuffers.GetData());
        }

        // Use the DRS render viewport override when set; fall back to physical size.
        glViewport(0, 0, static_cast<GLsizei>(GetActiveViewportWidth()), static_cast<GLsizei>(GetActiveViewportHeight()));
    }

    void OpenGLFramebuffer::Unbind()
    {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }

    void OpenGLFramebuffer::SetRenderViewportSize(const u32 width, const u32 height)
    {
        m_RenderViewportWidth = width;
        m_RenderViewportHeight = height;
    }

    void OpenGLFramebuffer::Resize(u32 width, u32 height)
    {
        if ((0 == width) || (0 == height) || (width > s_MaxFramebufferSize) || (height > s_MaxFramebufferSize))
        {
            OLO_CORE_WARN("Attempted to resize framebuffer to {0}, {1}", width, height);
            return;
        }

        const bool extentChanged = width != m_Specification.Width || height != m_Specification.Height;
        m_Specification.Width = width;
        m_Specification.Height = height;
        // Physical resize supersedes the DRS override — clear it so the new
        // physical size is used directly until SetRenderScale() re-applies.
        m_RenderViewportWidth = 0;
        m_RenderViewportHeight = 0;

        // An unchanged extent keeps the attachments: the spec is immutable apart
        // from its extent, and a render-path switch resizes every graph node to
        // the unchanged viewport (issue #1511, the Vulkan twin's comment).
        if (!extentChanged && m_RendererID != 0)
            return;

        Invalidate();
    }

    int OpenGLFramebuffer::ReadPixel(const u32 attachmentIndex, const int x, const int y)
    {
        OLO_CORE_ASSERT(attachmentIndex < m_ColorAttachments.Num(),
                        "ReadPixel: attachment index {} >= count {}", attachmentIndex, m_ColorAttachments.Num());

        glBindFramebuffer(GL_READ_FRAMEBUFFER, m_RendererID);
        glReadBuffer(GL_COLOR_ATTACHMENT0 + attachmentIndex);
        int pixelData{};
        glReadPixels(x, y, 1, 1, GL_RED_INTEGER, GL_INT, &pixelData);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        return pixelData;
    }

    void OpenGLFramebuffer::ClearAttachment(const u32 attachmentIndex, const int value)
    {
        OLO_CORE_ASSERT(attachmentIndex < m_ColorAttachments.Num(),
                        "ClearAttachment: attachment index {} >= count {}", attachmentIndex, m_ColorAttachments.Num());

        auto const& spec = m_ColorAttachmentSpecifications[attachmentIndex];
        glClearTexImage(m_ColorAttachments[attachmentIndex], 0, Utils::OloFBTextureFormatToGL(spec.TextureFormat), GL_INT, &value);
    }

    void OpenGLFramebuffer::ClearAttachment(const u32 attachmentIndex, const glm::vec4& value)
    {
        OLO_CORE_ASSERT(attachmentIndex < m_ColorAttachments.Num(),
                        "ClearAttachment: attachment index {} >= count {}", attachmentIndex, m_ColorAttachments.Num());

        // See ClearAllAttachments(): a stale bound program would be
        // revalidated by the driver during this framebuffer clear.
        Utils::GLClearProgramGuard programGuard;

        // Use glClearBufferfv to clear a specific color buffer
        glClearBufferfv(GL_COLOR, static_cast<GLint>(attachmentIndex), glm::value_ptr(value));
    }

    bool OpenGLFramebuffer::AttachDepthTextureArrayLayer(RHI::ResourceHandle textureArray, u32 layer)
    {
        OLO_PROFILE_FUNCTION();

        const GLenum attachmentType = (m_DepthAttachmentSpecification.TextureFormat == FramebufferTextureFormat::DEPTH_COMPONENT32F || m_DepthAttachmentSpecification.TextureFormat == FramebufferTextureFormat::ShadowDepth)
                                          ? GL_DEPTH_ATTACHMENT
                                          : GL_DEPTH_STENCIL_ATTACHMENT;

        const auto texture = Utils::ResolveNativeAs(textureArray, RHI::ResourceKind::Texture);
        if (texture == 0)
        {
            // Attaching name 0 would detach the current image, and the layer
            // query below is invalid on a detached attachment.
            OLO_CORE_ERROR("OpenGLFramebuffer::AttachDepthTextureArrayLayer: unresolvable texture-array handle");
            return false;
        }
        glNamedFramebufferTextureLayer(
            m_RendererID,
            attachmentType,
            texture,
            0, // mip level
            static_cast<GLint>(layer));

        // A rejected attach (an invalid layer, an incompatible texture) leaves
        // the previous attachment in place, and that framebuffer can still be
        // complete: ask what is attached, not only whether it is complete.
        GLint attachedName = 0;
        GLint attachedLayer = -1;
        glGetNamedFramebufferAttachmentParameteriv(m_RendererID, attachmentType, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
                                                   &attachedName);
        glGetNamedFramebufferAttachmentParameteriv(m_RendererID, attachmentType, GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LAYER,
                                                   &attachedLayer);
        if (static_cast<GLuint>(attachedName) != texture || attachedLayer != static_cast<GLint>(layer))
        {
            OLO_CORE_ERROR("OpenGLFramebuffer::AttachDepthTextureArrayLayer: texture {} layer {} not attached "
                           "(attached: texture {} layer {})",
                           texture, layer, attachedName, attachedLayer);
            return false;
        }
        const bool complete = glCheckNamedFramebufferStatus(m_RendererID, GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        OLO_CORE_ASSERT(complete, "Framebuffer incomplete after attaching depth texture array layer {}", layer);
        return complete;
    }

    void OpenGLFramebuffer::ClearAllAttachments(const glm::vec4& clearColor, int entityIdClear)
    {
        // A program left bound by the previous pass would be revalidated
        // against this framebuffer by the driver during the clears below
        // (NVIDIA id 131218 vertex-shader recompile) — unbind it for the clears.
        Utils::GLClearProgramGuard programGuard;

        // Only clear depth/stencil if this FBO actually has a depth attachment
        if (m_DepthAttachmentSpecification.TextureFormat != FramebufferTextureFormat::None)
        {
            GLbitfield clearBits = GL_DEPTH_BUFFER_BIT;
            GLint previousStencilWriteMask = 0;
            bool restoreStencilWriteMask = false;
            if (m_DepthAttachmentSpecification.TextureFormat == FramebufferTextureFormat::DEPTH24STENCIL8)
            {
                clearBits |= GL_STENCIL_BUFFER_BIT;
                glClearStencil(0);

                glGetIntegerv(GL_STENCIL_WRITEMASK, &previousStencilWriteMask);
                if (previousStencilWriteMask == 0)
                {
                    // Clearing stencil with write-mask 0x00 is a no-op and emits
                    // GL debug warning 131076. Temporarily enable stencil writes.
                    glStencilMask(0xFF);
                    restoreStencilWriteMask = true;
                }
            }
            {
                // The depth clear honours glDepthMask; a pass that left depth
                // writes off would drop it and keep last frame's depth (#1710).
                Utils::GLClearDepthMaskGuard depthMaskGuard;
                glClearDepth(1.0);
                glClear(clearBits);
            }

            if (restoreStencilWriteMask)
            {
                glStencilMask(static_cast<GLuint>(previousStencilWriteMask));
            }
        }

        // Clear each color attachment based on its type. The per-buffer clears
        // honour the colour masks an earlier draw left (#1417), so open them.
        Utils::GLClearColorMaskGuard colorMaskGuard;
        for (sizet i = 0; i < m_ColorAttachmentSpecifications.Num(); ++i)
        {
            auto const& spec = m_ColorAttachmentSpecifications[i];
            if (spec.TextureFormat == FramebufferTextureFormat::RED_INTEGER)
            {
                // Clear integer attachments with glClearBufferiv
                GLint clearValue = entityIdClear;
                glClearBufferiv(GL_COLOR, static_cast<GLint>(i), &clearValue);
            }
            else
            {
                // Clear float attachments with glClearBufferfv
                glClearBufferfv(GL_COLOR, static_cast<GLint>(i), glm::value_ptr(clearColor));
            }
        }
    }

} // namespace OloEngine
