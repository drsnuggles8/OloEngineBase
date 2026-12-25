#include "OloEnginePCH.h"
#include "Platform/OpenGL/OpenGLTexture3D.h"
#include "Platform/OpenGL/OpenGLSamplers.h"
#include "Platform/OpenGL/OpenGLUtilities.h"
#include "OloEngine/Renderer/Commands/FrameResourceManager.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/Renderer.h"

#include <glad/gl.h>

namespace OloEngine
{
    namespace
    {
        auto Texture3DFormatToGL(Texture3DFormat format) -> GLenum
        {
            switch (format)
            {
                case Texture3DFormat::RGBA8:
                    return GL_RGBA8;
                case Texture3DFormat::RGBA16F:
                    return GL_RGBA16F;
                case Texture3DFormat::RGBA32F:
                    return GL_RGBA32F;
                case Texture3DFormat::R32F:
                    return GL_R32F;
            }
            OLO_CORE_ASSERT(false, "Unknown Texture3DFormat");
            return 0;
        }

        auto Texture3DFormatBytesPerPixel(Texture3DFormat format) -> sizet
        {
            switch (format)
            {
                case Texture3DFormat::RGBA8:
                    return 4;
                case Texture3DFormat::RGBA16F:
                    return 8;
                case Texture3DFormat::RGBA32F:
                    return 16;
                case Texture3DFormat::R32F:
                    return 4;
            }
            OLO_CORE_ASSERT(false, "Unknown Texture3DFormat");
            return 0;
        }

        // Client (glTextureSubImage3D) format/type pair matching the internal
        // formats above and Texture3DFormatBytesPerPixel's sizes -- RGBA8 is
        // normalized u8, RGBA16F is HALF-float client data (8 bytes a texel,
        // what the size check and the Vulkan backend both expect), R32F and
        // RGBA32F are f32. RGBA16F used to say GL_FLOAT here, so the one
        // buffer the size check accepted was read as twice its length (#1445).
        void Texture3DFormatToGLClient(Texture3DFormat format, GLenum& outFormat, GLenum& outType)
        {
            switch (format)
            {
                case Texture3DFormat::RGBA8:
                    outFormat = GL_RGBA;
                    outType = GL_UNSIGNED_BYTE;
                    return;
                case Texture3DFormat::RGBA16F:
                    outFormat = GL_RGBA;
                    outType = GL_HALF_FLOAT;
                    return;
                case Texture3DFormat::RGBA32F:
                    outFormat = GL_RGBA;
                    outType = GL_FLOAT;
                    return;
                case Texture3DFormat::R32F:
                    outFormat = GL_RED;
                    outType = GL_FLOAT;
                    return;
            }
            OLO_CORE_ASSERT(false, "Unknown Texture3DFormat");
            outFormat = GL_RGBA;
            outType = GL_FLOAT;
        }
    } // namespace

    OpenGLTexture3D::OpenGLTexture3D(const Texture3DSpecification& spec)
        : m_Width(spec.Width), m_Height(spec.Height), m_Depth(spec.Depth), m_Specification(spec)
    {
        OLO_PROFILE_FUNCTION();

        if (m_Width == 0 || m_Height == 0 || m_Depth == 0)
        {
            OLO_CORE_ERROR("OpenGLTexture3D: Invalid dimensions ({}x{}x{}) — all must be > 0",
                           m_Width, m_Height, m_Depth);
            return;
        }

        GLenum internalFormat = Texture3DFormatToGL(spec.Format);

        glCreateTextures(GL_TEXTURE_3D, 1, &m_RendererID);
        m_RHIHandle.Sync(RHI::ResourceKind::Texture, m_RendererID, RHI::Backend::OpenGL);
        glTextureStorage3D(m_RendererID, 1, internalFormat,
                           static_cast<GLsizei>(m_Width),
                           static_cast<GLsizei>(m_Height),
                           static_cast<GLsizei>(m_Depth));

        // Trilinear filtering for smooth volume interpolation
        glTextureParameteri(m_RendererID, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTextureParameteri(m_RendererID, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

        // Repeat for tiling noise volumes; clamp-to-edge otherwise (samples
        // outside the grid get the boundary value — e.g. wind fields)
        const GLint wrapMode = spec.Repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE;
        glTextureParameteri(m_RendererID, GL_TEXTURE_WRAP_S, wrapMode);
        glTextureParameteri(m_RendererID, GL_TEXTURE_WRAP_T, wrapMode);
        glTextureParameteri(m_RendererID, GL_TEXTURE_WRAP_R, wrapMode);

        // Track GPU memory allocation
        sizet bytesPerPixel = Texture3DFormatBytesPerPixel(spec.Format);
        sizet textureMemory = static_cast<sizet>(m_Width) * m_Height * m_Depth * bytesPerPixel;
        OLO_TRACK_GPU_ALLOC(this,
                            textureMemory,
                            RendererMemoryTracker::ResourceType::Other,
                            "OpenGL Texture3D");
    }

    OpenGLTexture3D::~OpenGLTexture3D()
    {
        OLO_PROFILE_FUNCTION();
        // Resident until the deferred delete runs: counted as retiring (#1342).
        u64 retireTicket = 0;
        if (m_RendererID != 0)
        {
            retireTicket = OLO_TRACK_RETIRE(this);
        }

        // Every texture type that mints an RHI handle owes this — see
        // Utils::RetireTextureViews. A Texture3D is the wind field, the
        // volumetric-fog scatter/integrated volumes, the cloud noise volumes and
        // the terrain-erosion heightmap, all of which are bound as storage-image
        // descriptors through the heap, so destroying one used to leave a
        // resident image handle on a texture that was about to be deleted
        // (issue #691).
        Utils::RetireTextureViews(m_RHIHandle.Get());

        u32 id = m_RendererID;
        // A texture whose load failed never created a GL object (id 0), and a
        // process without a GL context (OloServer, the fuzz harnesses) has no
        // glDeleteTextures to call: releasing nothing must not need GL (#1917).
        if (id == 0)
        {
            OLO_TRACK_RELEASE_RETIRED(retireTicket);
        }
        else
        {
            FrameResourceManager::Get().SubmitForDeletion([id, retireTicket]()
                                                          {
                                                              glDeleteTextures(1, &id);
                                                              OLO_TRACK_RELEASE_RETIRED(retireTicket); });
        }
    }

    void OpenGLTexture3D::Bind(u32 slot) const
    {
        OLO_PROFILE_FUNCTION();
        OpenGLSamplers::BindTextureUnit(slot, m_RendererID);
        RendererProfiler::GetInstance().IncrementCounter(RendererProfiler::MetricType::TextureBinds, 1);
    }

    bool OpenGLTexture3D::SetData(const void* data, u32 size)
    {
        OLO_PROFILE_FUNCTION();

        if (m_RendererID == 0)
        {
            OLO_CORE_ERROR("OpenGLTexture3D::SetData: texture failed to create, dropping upload");
            return false;
        }

        const sizet bytesPerTexel = Texture3DFormatBytesPerPixel(m_Specification.Format);
        const u64 expected = static_cast<u64>(m_Width) * m_Height * m_Depth * bytesPerTexel;
        if (static_cast<u64>(size) != expected)
        {
            OLO_CORE_ERROR("OpenGLTexture3D::SetData: got {} bytes, expected {} ({}x{}x{}) — dropping the upload",
                           size, expected, m_Width, m_Height, m_Depth);
            return false;
        }

        GLenum clientFormat = GL_RGBA;
        GLenum clientType = GL_FLOAT;
        Texture3DFormatToGLClient(m_Specification.Format, clientFormat, clientType);

        glTextureSubImage3D(m_RendererID, 0, 0, 0, 0,
                            static_cast<GLsizei>(m_Width), static_cast<GLsizei>(m_Height), static_cast<GLsizei>(m_Depth),
                            clientFormat, clientType, data);
        return true;
    }

    // (The Texture3D::Create factory moved to Renderer/Texture3D.cpp — the
    // backend switch cannot live in a Platform/OpenGL/ TU once a second
    // backend exists, issue #691.)
} // namespace OloEngine
