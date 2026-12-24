#include "OloEnginePCH.h"
#include "Platform/OpenGL/OpenGLTextureCubemap.h"
#include "Platform/OpenGL/OpenGLSamplers.h"

#include "Platform/OpenGL/OpenGLPixelStoreGuard.h"
#include "Platform/OpenGL/OpenGLUtilities.h"
#include "OloEngine/Renderer/Commands/FrameResourceManager.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"
#include "OloEngine/Renderer/Debug/GPUResourceInspector.h"

#include <stb_image/stb_image.h>

namespace OloEngine
{
    namespace
    {
        // The persistent GL_PIXEL_UNPACK_BUFFER staging buffer UploadFace() uploads
        // through (see the rationale at its use site). It was a function-local static
        // with no release site of any kind: created on the first cubemap face upload,
        // grown by glNamedBufferData to the largest face the session ever uploaded, and
        // still owning that storage at process exit. File-scope so
        // ShutdownSharedResources() can delete it while the context is current (#839).
        GLuint s_UnpackStagingPBO = 0;
    } // namespace

    void OpenGLTextureCubemap::ShutdownSharedResources()
    {
        if (s_UnpackStagingPBO != 0)
        {
            glDeleteBuffers(1, &s_UnpackStagingPBO);
            s_UnpackStagingPBO = 0;
        }
    }

    namespace Utils
    {
        [[nodiscard("Store this!")]] static GLenum OloEngineImageFormatToGLDataFormat(ImageFormat format)
        {
            switch (format)
            {
                case ImageFormat::R8:
                    return GL_RED;
                case ImageFormat::RGB8:
                    return GL_RGB;
                case ImageFormat::RGBA8:
                    return GL_RGBA;
                case ImageFormat::R32F:
                    return GL_RED;
                case ImageFormat::RG32F:
                    return GL_RG;
                case ImageFormat::RGB32F:
                    return GL_RGB;
                case ImageFormat::RGBA32F:
                    return GL_RGBA;
                case ImageFormat::DEPTH24STENCIL8:
                    return GL_DEPTH_STENCIL;
                case ImageFormat::RGBA32UI:
                case ImageFormat::BC4:
                case ImageFormat::BC7:
                case ImageFormat::BC5:
                case ImageFormat::BC6H:
                case ImageFormat::BC6HS:
                    // Neither an integer texel format nor a block-compressed one is
                    // produced for a cubemap face; a
                    // compressed face would need glCompressedTextureSubImage3D. Return 0
                    // (unsupported) explicitly so a stray value is a defined error, not an
                    // out-of-range assert fall-through.
                    OLO_CORE_ASSERT(false, "Block-compressed cubemaps are not supported");
                    return 0;
            }

            OLO_CORE_ASSERT(false, "Unknown ImageFormat!");
            return 0;
        }

        [[nodiscard("Store this!")]] static GLenum OloEngineImageFormatToGLInternalFormat(ImageFormat format)
        {
            switch (format)
            {
                case ImageFormat::R8:
                    return GL_R8;
                case ImageFormat::RGB8:
                    return GL_RGB8;
                case ImageFormat::RGBA8:
                    return GL_RGBA8;
                case ImageFormat::R32F:
                    return GL_R32F;
                case ImageFormat::RG32F:
                    return GL_RG32F;
                case ImageFormat::RGB32F:
                    return GL_RGB32F;
                case ImageFormat::RGBA32F:
                    return GL_RGBA32F;
                case ImageFormat::DEPTH24STENCIL8:
                    return GL_DEPTH24_STENCIL8;
                case ImageFormat::RGBA32UI:
                case ImageFormat::BC4:
                case ImageFormat::BC7:
                case ImageFormat::BC5:
                case ImageFormat::BC6H:
                case ImageFormat::BC6HS:
                    // Neither is produced for a cubemap face.
                    OLO_CORE_ASSERT(false, "Block-compressed cubemaps are not supported");
                    return 0;
            }

            OLO_CORE_ASSERT(false, "Unknown ImageFormat!");
            return 0;
        }

        struct FormatInfo
        {
            u32 BytesPerPixel = 0; // 0 indicates unsupported format
            GLenum DataType = 0;   // 0 indicates unsupported format
        };

        [[nodiscard("Store this!")]] static FormatInfo GetFormatInfo(ImageFormat format)
        {
            FormatInfo info;
            switch (format)
            {
                case ImageFormat::R8:
                    info.BytesPerPixel = 1;
                    info.DataType = GL_UNSIGNED_BYTE;
                    break;
                case ImageFormat::RGB8:
                    info.BytesPerPixel = 3;
                    info.DataType = GL_UNSIGNED_BYTE;
                    break;
                case ImageFormat::RGBA8:
                    info.BytesPerPixel = 4;
                    info.DataType = GL_UNSIGNED_BYTE;
                    break;
                case ImageFormat::R32F:
                    info.BytesPerPixel = 4;
                    info.DataType = GL_FLOAT;
                    break;
                case ImageFormat::RG32F:
                    info.BytesPerPixel = 8;
                    info.DataType = GL_FLOAT;
                    break;
                case ImageFormat::RGB32F:
                    info.BytesPerPixel = 12;
                    info.DataType = GL_FLOAT;
                    break;
                case ImageFormat::RGBA32F:
                    info.BytesPerPixel = 16;
                    info.DataType = GL_FLOAT;
                    break;
                case ImageFormat::DEPTH24STENCIL8:
                    info.BytesPerPixel = 4;
                    info.DataType = GL_UNSIGNED_INT_24_8;
                    break;
                default:
                    // Mark unsupported formats
                    OLO_CORE_ERROR("OpenGLTextureCubemap::GetFormatInfo: Unsupported ImageFormat ({}). Using default RGBA8.", static_cast<u32>(format));
                    info.BytesPerPixel = 0;
                    info.DataType = 0;
                    break;
            }
            return info;
        }
    } // namespace Utils

    OpenGLTextureCubemap::OpenGLTextureCubemap(const CubemapSpecification& specification)
        : m_CubemapSpecification(specification), m_Width(m_CubemapSpecification.Width), m_Height(m_CubemapSpecification.Height)
    {
        OLO_PROFILE_FUNCTION();

        // Set up TextureSpecification from CubemapSpecification
        m_Specification.Width = m_CubemapSpecification.Width;
        m_Specification.Height = m_CubemapSpecification.Height;
        m_Specification.Format = m_CubemapSpecification.Format;
        m_Specification.GenerateMips = m_CubemapSpecification.GenerateMips;

        // Block-compressed cubemaps aren't produced by the cook path; the format->GL
        // helpers below return 0 for them (an assert in debug, but silently in release).
        // Bail before any GL call so glTextureStorage2D never sees an invalid internal
        // format — GetFormatInfo() further down would otherwise be the only line to catch it.
        if (IsCompressedFormat(m_CubemapSpecification.Format))
        {
            OLO_CORE_ERROR("OpenGLTextureCubemap: block-compressed format {} is not supported for cubemaps",
                           static_cast<u32>(m_CubemapSpecification.Format));
            m_RendererID = 0;
            m_RHIHandle.Sync(RHI::ResourceKind::Texture, m_RendererID, RHI::Backend::OpenGL);
            m_IsLoaded = false;
            return;
        }

        m_InternalFormat = Utils::OloEngineImageFormatToGLInternalFormat(m_CubemapSpecification.Format);
        m_DataFormat = Utils::OloEngineImageFormatToGLDataFormat(m_CubemapSpecification.Format);

        glCreateTextures(GL_TEXTURE_CUBE_MAP, 1, &m_RendererID);
        m_RHIHandle.Sync(RHI::ResourceKind::Texture, m_RendererID, RHI::Backend::OpenGL);

        const u32 mipLevels = GetMipLevelCount();

        glTextureStorage2D(m_RendererID, static_cast<GLsizei>(mipLevels), m_InternalFormat,
                           static_cast<int>(m_Width), static_cast<int>(m_Height));

        // Set texture parameters appropriate for cubemaps
        glTextureParameteri(m_RendererID, GL_TEXTURE_MIN_FILTER, m_CubemapSpecification.GenerateMips ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
        glTextureParameteri(m_RendererID, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTextureParameteri(m_RendererID, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTextureParameteri(m_RendererID, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTextureParameteri(m_RendererID, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);

        // Calculate memory usage for all mip levels across 6 faces
        auto formatInfo = Utils::GetFormatInfo(m_Specification.Format);
        if (formatInfo.BytesPerPixel == 0)
        {
            OLO_CORE_ERROR("OpenGLTextureCubemap: Unsupported image format during initialization");
            glDeleteTextures(1, &m_RendererID);
            m_RendererID = 0;
            m_RHIHandle.Sync(RHI::ResourceKind::Texture, m_RendererID, RHI::Backend::OpenGL);
            return;
        }
        const sizet cubemapMemory = CalculateCubemapMemory(formatInfo.BytesPerPixel, mipLevels);

        // Track GPU memory allocation
        OLO_TRACK_GPU_ALLOC(this,
                            cubemapMemory,
                            RendererMemoryTracker::ResourceType::TextureCubemap,
                            "OpenGL TextureCubemap (spec)");

        // Register with GPU Resource Inspector
        GPUResourceInspector::GetInstance().RegisterTextureCubemap(m_RendererID, "TextureCubemap (spec)", "TextureCubemap");

        m_IsLoaded = true;
        m_Path = "Generated Cubemap";
    }

    OpenGLTextureCubemap::OpenGLTextureCubemap(std::span<const FString> facePaths)
    {
        OLO_PROFILE_FUNCTION();

        OLO_CORE_ASSERT(facePaths.size() == 6, "Cubemap must have exactly 6 face textures!");
        m_HasAlphaChannel = false;

        m_Path = facePaths[0] + ",..."; // Store abbreviated path of the first face + indication of more
        LoadFaces(facePaths);
    }
    OpenGLTextureCubemap::~OpenGLTextureCubemap()
    {
        OLO_PROFILE_FUNCTION();

        // The GL object is deleted two frames from now; until then its storage is still
        // resident and the memory report counts it as retiring (#1342).
        const u64 retireTicket = OLO_TRACK_RETIRE(this);

        // Unregister from GPU Resource Inspector
        GPUResourceInspector::GetInstance().UnregisterResource(m_RendererID);

        // Both lifecycle calls, through the shared helper — the same skip-bind
        // hazard applies when the recycled ID is later supplied for a cubemap
        // slot, and the heap's descriptors name the GL object and so dangle
        // across this deletion (issue #691).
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

    void OpenGLTextureCubemap::LoadFaces(std::span<const FString> facePaths)
    {
        OLO_PROFILE_FUNCTION();

        glCreateTextures(GL_TEXTURE_CUBE_MAP, 1, &m_RendererID);
        m_RHIHandle.Sync(RHI::ResourceKind::Texture, m_RendererID, RHI::Backend::OpenGL);

        int width;
        int height;
        int channels;
        // Use thread-local API — see OpenGLTexture2D for the latching-override hazard.
        stbi_set_flip_vertically_on_load_thread(0); // Don't flip cubemap textures

        // First pass: check sizes and determine format
        bool firstFace = true;
        for (u32 i = 0; i < 6; ++i)
        {
            stbi_uc* data = stbi_load(facePaths[i].GetData(), &width, &height, &channels, 0);
            if (!data)
            {
                OLO_CORE_ERROR("Failed to load cubemap face {}: {}", i, facePaths[i].ToView());
                stbi_image_free(data);
                return;
            }

            // Check if all images have the same dimensions
            if (firstFace)
            {
                m_Width = static_cast<u32>(width);
                m_Height = static_cast<u32>(height);
                firstFace = false;

                // Set up the texture format based on the first face
                switch (channels)
                {
                    case 1:
                        m_InternalFormat = GL_R8;
                        m_DataFormat = GL_RED;
                        break;
                    case 3:
                        m_InternalFormat = GL_RGB8;
                        m_DataFormat = GL_RGB;
                        break;
                    case 4:
                        m_InternalFormat = GL_RGBA8;
                        m_DataFormat = GL_RGBA;
                        m_HasAlphaChannel = true;
                        break;
                    default:
                        OLO_CORE_ERROR("Unsupported number of channels for cubemap texture: {}", channels);
                        stbi_image_free(data);
                        return;
                }

                // Set up specifications
                m_CubemapSpecification.Width = m_Width;
                m_CubemapSpecification.Height = m_Height;
                m_CubemapSpecification.Format = channels == 1 ? ImageFormat::R8 : (channels == 3 ? ImageFormat::RGB8 : ImageFormat::RGBA8);
                m_CubemapSpecification.GenerateMips = true;

                m_Specification.Width = m_Width;
                m_Specification.Height = m_Height;
                m_Specification.Format = m_CubemapSpecification.Format;
                m_Specification.GenerateMips = true;

                // Allocate storage for the cubemap (full mip chain)
                const u32 mipLevels = GetMipLevelCount();
                glTextureStorage2D(m_RendererID, static_cast<GLsizei>(mipLevels), m_InternalFormat, width, height);
            }
            else if (static_cast<u32>(width) != m_Width || static_cast<u32>(height) != m_Height)
            {
                OLO_CORE_ERROR("Cubemap face {} has inconsistent dimensions", i);
                stbi_image_free(data);
                return;
            }
            else
            {
                // No additional handling required.
            }

            stbi_image_free(data);
        }

        // Second pass: load and upload each face
        // Set alignment to 1 for safety — RGB (3-byte) rows may not be 4-byte aligned.
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        for (u32 i = 0; i < 6; ++i)
        {
            stbi_uc* data = stbi_load(facePaths[i].GetData(), &width, &height, &channels, 0);
            if (!data)
            {
                OLO_CORE_ERROR("Failed to load cubemap face {}: {}", i, facePaths[i].ToView());
                continue;
            }

            glTextureSubImage3D(
                m_RendererID,
                0,                          // Mipmap level
                0, 0,                       // X and Y offsets
                i,                          // Face index (Z offset in 3D texture terms)
                static_cast<int>(m_Width),  // Width
                static_cast<int>(m_Height), // Height
                1,                          // Depth (1 for a single face)
                m_DataFormat,               // Format of the pixel data
                GL_UNSIGNED_BYTE,           // Data type
                data                        // Pixel data
            );

            stbi_image_free(data);
        }
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4); // Restore default

        // Set texture parameters appropriate for cubemaps
        glTextureParameteri(m_RendererID, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTextureParameteri(m_RendererID, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTextureParameteri(m_RendererID, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTextureParameteri(m_RendererID, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTextureParameteri(m_RendererID, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);

        // Generate mipmaps
        glGenerateTextureMipmap(m_RendererID);

        // Calculate memory usage including all mip levels across 6 faces
        auto formatInfo = Utils::GetFormatInfo(m_CubemapSpecification.Format);
        if (formatInfo.BytesPerPixel == 0)
        {
            OLO_CORE_ERROR("OpenGLTextureCubemap: Unsupported image format during LoadFromFileArray");
            return;
        }
        const sizet cubemapMemory = CalculateCubemapMemory(formatInfo.BytesPerPixel, GetMipLevelCount());

        // Track GPU memory allocation
        OLO_TRACK_GPU_ALLOC(this,
                            cubemapMemory,
                            RendererMemoryTracker::ResourceType::TextureCubemap,
                            "OpenGL TextureCubemap (loaded)");

        // Register with GPU Resource Inspector
        GPUResourceInspector::GetInstance().RegisterTextureCubemap(m_RendererID, m_Path.ToStdString(), "TextureCubemap (loaded)");

        m_IsLoaded = true;
        OLO_CORE_TRACE("Loaded cubemap with {} faces, dimensions: {}x{}", facePaths.size(), m_Width, m_Height);
    }

    void OpenGLTextureCubemap::SetData(void* /*data*/, u32 /*size*/)
    {
        OLO_PROFILE_FUNCTION();

        OLO_CORE_ERROR("SetData is not supported for cubemaps, use SetFaceData instead");
    }

    void OpenGLTextureCubemap::SetFaceData(u32 faceIndex, void* data, u32 size)
    {
        OLO_PROFILE_FUNCTION();

        OLO_CORE_ASSERT(faceIndex < 6, "Face index out of range! Must be 0-5.");

        auto formatInfo = Utils::GetFormatInfo(m_CubemapSpecification.Format);

        if (formatInfo.BytesPerPixel == 0)
        {
            OLO_CORE_ERROR("SetFaceData: Unsupported image format for cubemap face {}", faceIndex);
            return;
        }

        OLO_CORE_ASSERT(size == m_Width * m_Height * formatInfo.BytesPerPixel,
                        "Data size doesn't match face dimensions! Expected: {}, Got: {}",
                        m_Width * m_Height * formatInfo.BytesPerPixel, size);

        // Ensure correct pixel unpack alignment for formats where row size
        // is not a multiple of 4 (e.g. RGB8 with odd widths, R8 formats).
        GLint prevAlignment = 4;
        auto const rowBytes = m_Width * formatInfo.BytesPerPixel;
        if (rowBytes % 4 != 0)
        {
            glGetIntegerv(GL_UNPACK_ALIGNMENT, &prevAlignment);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        }

        glTextureSubImage3D(
            m_RendererID,
            0,                          // Mipmap level
            0, 0,                       // X and Y offsets
            faceIndex,                  // Face index (Z offset in 3D texture terms)
            static_cast<int>(m_Width),  // Width
            static_cast<int>(m_Height), // Height
            1,                          // Depth (1 for a single face)
            m_DataFormat,               // Format of the pixel data
            formatInfo.DataType,        // Data type (float for HDR formats)
            data                        // Pixel data
        );

        if (rowBytes % 4 != 0)
        {
            glPixelStorei(GL_UNPACK_ALIGNMENT, prevAlignment);
        }

        if (m_CubemapSpecification.GenerateMips)
            glGenerateTextureMipmap(m_RendererID);
    }

    bool OpenGLTextureCubemap::SetFaceDataMip(u32 faceIndex, u32 mipLevel, void* data, u32 size)
    {
        OLO_PROFILE_FUNCTION();

        OLO_CORE_ASSERT(faceIndex < 6, "Face index out of range! Must be 0-5.");

        auto formatInfo = Utils::GetFormatInfo(m_CubemapSpecification.Format);

        if (formatInfo.DataType == 0 || formatInfo.BytesPerPixel == 0)
        {
            OLO_CORE_ERROR("SetFaceDataMip: Unsupported image format for cubemap face {} mip {}", faceIndex, mipLevel);
            return false;
        }

        if (mipLevel >= GetMipLevelCount())
        {
            OLO_CORE_ERROR("SetFaceDataMip: mipLevel {} out of range (max {})", mipLevel, GetMipLevelCount() - 1);
            return false;
        }

        u32 mipWidth = std::max(1u, m_Width >> mipLevel);
        u32 mipHeight = std::max(1u, m_Height >> mipLevel);

        if (size != mipWidth * mipHeight * formatInfo.BytesPerPixel)
        {
            OLO_CORE_ERROR("SetFaceDataMip: Data size mismatch for mip {} face {} (expected {}, got {})",
                           mipLevel, faceIndex, mipWidth * mipHeight * formatInfo.BytesPerPixel, size);
            return false;
        }

        // Ensure correct pixel unpack alignment for formats where row size
        // is not a multiple of 4 (e.g. RGB8 with odd widths, R8 formats).
        GLint prevAlignment = 4;
        auto const rowBytes = mipWidth * formatInfo.BytesPerPixel;
        if (rowBytes % 4 != 0)
        {
            glGetIntegerv(GL_UNPACK_ALIGNMENT, &prevAlignment);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        }

        // Upload the face data through a persistent Pixel Buffer Object (a GPU-side copy)
        // instead of a client-pointer glTextureSubImage3D. The direct client-pointer upload
        // intermittently faults inside the NVIDIA threaded driver when a cubemap is created
        // and uploaded during scene-reload churn — an access violation that surfaces at
        // present (nvoglv64!DrvPresentBuffers) with this call on the stack, via
        // IBLCache::LoadCubemapFromCache rebuilding the skybox IBL on a runtime scene reopen.
        // Staging through a PBO avoids it entirely (measured: 90 reloads clean vs. crashing
        // within ~3 reloads on the direct path). One persistent staging buffer — no per-call
        // create/delete, so it adds no buffer-id churn; a single GL context on the main thread
        // makes the shared static race-free. GL_UNPACK_ALIGNMENT (set above) still applies to
        // the PBO read.
        if (s_UnpackStagingPBO == 0)
            glCreateBuffers(1, &s_UnpackStagingPBO);
        // Save + restore whatever was bound to GL_PIXEL_UNPACK_BUFFER rather than assume 0,
        // so this upload never clobbers a caller's unpack-buffer binding.
        GLint prevUnpackPBO = 0;
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &prevUnpackPBO);
        glNamedBufferData(s_UnpackStagingPBO, static_cast<GLsizeiptr>(size), data, GL_STREAM_DRAW);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, s_UnpackStagingPBO);
        glTextureSubImage3D(
            m_RendererID,
            static_cast<GLint>(mipLevel),
            0, 0,
            static_cast<GLint>(faceIndex),
            static_cast<GLsizei>(mipWidth),
            static_cast<GLsizei>(mipHeight),
            1,
            m_DataFormat,
            formatInfo.DataType,
            static_cast<const void*>(nullptr));
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, static_cast<GLuint>(prevUnpackPBO));

        if (rowBytes % 4 != 0)
        {
            glPixelStorei(GL_UNPACK_ALIGNMENT, prevAlignment);
        }

        return true;
    }

    void OpenGLTextureCubemap::GenerateMipmaps() const
    {
        OLO_PROFILE_FUNCTION();

        if (m_RendererID == 0)
            return;

        // No chain to fill for single-level cubemaps — skip the GL call rather than
        // letting the driver emit an INVALID_OPERATION on a 1-level texture.
        if (GetMipLevelCount() <= 1)
            return;

        glGenerateTextureMipmap(m_RendererID);
    }

    void OpenGLTextureCubemap::Invalidate(std::string_view /*path*/, u32 /*width*/, u32 /*height*/, const void* /*data*/, u32 /*channels*/)
    {
        OLO_CORE_ERROR("Invalidate is not supported for cubemaps");
    }

    void OpenGLTextureCubemap::Bind(const u32 slot) const
    {
        OLO_PROFILE_FUNCTION();

        OpenGLSamplers::BindTextureUnit(slot, m_RendererID);
    }

    u32 OpenGLTextureCubemap::GetMipLevelCount() const
    {
        // Use explicit mip count if provided (e.g., prefilter maps with
        // precomputed roughness-convolved levels that differ from the full chain).
        if (m_CubemapSpecification.MipLevels > 0)
        {
            return m_CubemapSpecification.MipLevels;
        }

        if (!m_CubemapSpecification.GenerateMips)
        {
            return 1;
        }

        // Calculate number of mip levels based on dimensions
        u32 maxDim = std::max(m_Width, m_Height);
        u32 levels = 1;
        while (maxDim > 1)
        {
            maxDim >>= 1;
            ++levels;
        }
        return levels;
    }

    bool OpenGLTextureCubemap::GetFaceData(u32 faceIndex, TArray64<u8>& outData, u32 mipLevel) const
    {
        OLO_PROFILE_FUNCTION();

        if (!m_IsLoaded || m_RendererID == 0)
        {
            OLO_CORE_ERROR("OpenGLTextureCubemap::GetFaceData: Cubemap not loaded");
            return false;
        }

        if (faceIndex >= 6)
        {
            OLO_CORE_ERROR("OpenGLTextureCubemap::GetFaceData: Face index {} out of range", faceIndex);
            return false;
        }

        // Calculate mip dimensions
        u32 mipWidth = std::max(1u, m_Width >> mipLevel);
        u32 mipHeight = std::max(1u, m_Height >> mipLevel);

        auto formatInfo = Utils::GetFormatInfo(m_CubemapSpecification.Format);
        if (formatInfo.BytesPerPixel == 0)
        {
            OLO_CORE_ERROR("OpenGLTextureCubemap::GetFaceData: Unsupported format for readback");
            return false;
        }

        sizet faceSize = static_cast<sizet>(mipWidth) * mipHeight * formatInfo.BytesPerPixel;
        outData.SetNum(faceSize, EAllowShrinking::No);

        // Drain leaked GL errors so the post-readback glGetError() check reflects
        // only glGetTextureSubImage. An inherited error (e.g. one a previous render
        // left pending in the same context) would otherwise be misattributed here,
        // making GetFaceData wrongly return false and callers such as
        // IBLPrecompute::ProjectCubemapToSH see a spurious "black" cubemap.
        Utils::DrainGLErrors();

        // `faceSize` is TIGHTLY packed and GL's default pack alignment is 4, so
        // an RGB8 face whose row is not a multiple of 4 bytes would fail
        // GL_INVALID_OPERATION here. Same guard, same reason, as the 2D path.
        const Utils::GLPackAlignmentScope packAlignment;

        // For cubemap face readback, we need to use glGetTextureSubImage (OpenGL 4.5+)
        // which allows reading a single layer/face from a cubemap
        glGetTextureSubImage(
            m_RendererID,
            static_cast<GLint>(mipLevel),    // mip level
            0, 0,                            // x, y offset
            static_cast<GLint>(faceIndex),   // z offset (face index)
            static_cast<GLsizei>(mipWidth),  // width
            static_cast<GLsizei>(mipHeight), // height
            1,                               // depth (1 face)
            m_DataFormat,                    // format
            formatInfo.DataType,             // type
            static_cast<GLsizei>(faceSize),  // buffer size
            outData.GetData()                // buffer
        );

        if (GLenum error = glGetError(); error != GL_NO_ERROR)
        {
            OLO_CORE_ERROR("OpenGLTextureCubemap::GetFaceData: GL error {}", error);
            return false;
        }

        return true;
    }

    bool OpenGLTextureCubemap::GetData(TArray64<u8>& outData, u32 mipLevel) const
    {
        OLO_PROFILE_FUNCTION();

        if (!m_IsLoaded || m_RendererID == 0)
        {
            OLO_CORE_ERROR("OpenGLTextureCubemap::GetData: Cubemap not loaded");
            return false;
        }

        // Calculate mip dimensions
        u32 mipWidth = std::max(1u, m_Width >> mipLevel);
        u32 mipHeight = std::max(1u, m_Height >> mipLevel);

        auto formatInfo = Utils::GetFormatInfo(m_CubemapSpecification.Format);
        if (formatInfo.BytesPerPixel == 0)
        {
            OLO_CORE_ERROR("OpenGLTextureCubemap::GetData: Unsupported format for readback");
            return false;
        }

        sizet faceSize = static_cast<sizet>(mipWidth) * mipHeight * formatInfo.BytesPerPixel;
        outData.SetNum(faceSize * 6, EAllowShrinking::No);

        // Reuse buffer for face data to avoid repeated allocations
        TArray64<u8> faceData;
        faceData.Reserve(faceSize);

        // Read all 6 faces
        for (u32 face = 0; face < 6; ++face)
        {
            faceData.Reset();
            if (!GetFaceData(face, faceData, mipLevel))
            {
                return false;
            }
            std::memcpy(outData.GetData() + face * faceSize, faceData.GetData(), faceSize);
        }

        return true;
    }

    sizet OpenGLTextureCubemap::CalculateCubemapMemory(u32 bytesPerPixel, u32 mipLevels) const
    {
        sizet total = 0;
        u32 mipW = m_Width;
        u32 mipH = m_Height;
        for (u32 mip = 0; mip < mipLevels; ++mip)
        {
            total += static_cast<sizet>(mipW) * mipH * bytesPerPixel * 6;
            mipW = std::max(1u, mipW >> 1);
            mipH = std::max(1u, mipH >> 1);
        }
        return total;
    }

} // namespace OloEngine
