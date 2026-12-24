#include "OloEnginePCH.h"
#include "Platform/OpenGL/OpenGLTexture.h"
#include "Platform/OpenGL/OpenGLSamplers.h"

#include "Platform/OpenGL/OpenGLPixelStoreGuard.h"
#include "Platform/OpenGL/OpenGLUtilities.h"
#include "OloEngine/Renderer/TextureCompression.h"
#include "OloEngine/Renderer/AlphaCoverageMips.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/RHI/RHIDescriptorHeap.h"
#include "OloEngine/Renderer/Commands/FrameResourceManager.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"
#include "OloEngine/Renderer/Debug/RendererMemoryFormat.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/Debug/GPUResourceInspector.h"

#define STB_IMAGE_IMPLEMENTATION
// stb_image's SSE2 JPEG decoder passes non-constant values to _mm_shufflelo_epi16
// when GCC inlines aggressively with AVX2 flags, causing "not an 8-bit immediate" errors.
#if defined(__GNUC__) && !defined(__clang__)
#define STBI_NO_SIMD
#endif
#include <stb_image/stb_image.h>

namespace OloEngine
{
    namespace Utils
    {

        [[nodiscard("Store this!")]] static GLenum OloEngineImageFormatToGLDataFormat(ImageFormat format)
        {
            switch (format)
            {
                case ImageFormat::R8:
                    return GL_RED;
                case ImageFormat::R8UI:
                    return GL_RED_INTEGER;
                case ImageFormat::R16UI:
                    return GL_RED_INTEGER;
                case ImageFormat::RG16UI:
                    return GL_RG_INTEGER;
                case ImageFormat::RG16F:
                    return GL_RG;
                case ImageFormat::RG8:
                    return GL_RG;
                case ImageFormat::RGB8:
                    return GL_RGB;
                case ImageFormat::RGBA8:
                    return GL_RGBA;
                case ImageFormat::RGBA16F:
                    return GL_RGBA;
                case ImageFormat::R32F:
                    return GL_RED;
                case ImageFormat::R32I:
                case ImageFormat::R32UI:
                    return GL_RED_INTEGER;
                case ImageFormat::RG32F:
                    return GL_RG;
                case ImageFormat::RGB32F:
                    return GL_RGB;
                case ImageFormat::RGBA32F:
                    return GL_RGBA;
                case ImageFormat::DEPTH24STENCIL8:
                    return GL_DEPTH_STENCIL;
                case ImageFormat::RGBA32UI:
                    // Integer texel format: the client format must be the _INTEGER one
                    // or the upload/readback silently converts through a float path.
                    return GL_RGBA_INTEGER;
                case ImageFormat::BC4:
                case ImageFormat::BC7:
                case ImageFormat::BC5:
                case ImageFormat::BC6H:
                case ImageFormat::BC6HS:
                    // Compressed formats upload via glCompressedTextureSubImage2D with no
                    // client pixel format; this value is unused for those paths.
                    return 0;
            }

            OLO_CORE_ASSERT(false, "Unknown ImageFormat!");
            return 0;
        }

        [[nodiscard("Store this!")]] static GLenum OloEngineImageFormatToGLInternalFormat(ImageFormat format, bool srgb = false)
        {
            switch (format)
            {
                case ImageFormat::R8:
                    return GL_R8;
                case ImageFormat::R8UI:
                    return GL_R8UI;
                case ImageFormat::R16UI:
                    return GL_R16UI;
                case ImageFormat::RG16UI:
                    return GL_RG16UI;
                case ImageFormat::RG16F:
                    return GL_RG16F;
                case ImageFormat::RG8:
                    // sRGB doesn't apply to 2-channel data textures.
                    return GL_RG8;
                case ImageFormat::RGB8:
                    // sRGB only applies to 8-bit color formats; the GPU converts
                    // sample reads from sRGB to linear automatically.
                    return srgb ? GL_SRGB8 : GL_RGB8;
                case ImageFormat::RGBA8:
                    return srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8;
                case ImageFormat::RGBA16F:
                    return GL_RGBA16F;
                case ImageFormat::R32F:
                    return GL_R32F;
                case ImageFormat::R32I:
                    return GL_R32I;
                case ImageFormat::R32UI:
                    return GL_R32UI;
                case ImageFormat::RG32F:
                    return GL_RG32F;
                case ImageFormat::RGB32F:
                    return GL_RGB32F;
                case ImageFormat::RGBA32F:
                    return GL_RGBA32F;
                case ImageFormat::DEPTH24STENCIL8:
                    return GL_DEPTH24_STENCIL8;
                case ImageFormat::BC7:
                    // BPTC. sRGB variant for colour data; UNORM for linear.
                    return srgb ? GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM : GL_COMPRESSED_RGBA_BPTC_UNORM;
                case ImageFormat::BC5:
                    // RGTC2 two-channel; always linear.
                    return GL_COMPRESSED_RG_RGTC2;
                case ImageFormat::BC4:
                    // RGTC1 single channel; always linear. A swizzle set after upload
                    // makes it sample (R,R,R,1) — see the compressed constructor.
                    return GL_COMPRESSED_RED_RGTC1;
                case ImageFormat::BC6H:
                    // BPTC RGB half-float, unsigned variant (non-negative HDR radiance).
                    // Always linear — sRGB does not apply to a float format.
                    return GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT;
                case ImageFormat::BC6HS:
                    // BPTC RGB half-float, signed variant (source data with negatives).
                    return GL_COMPRESSED_RGB_BPTC_SIGNED_FLOAT;
                case ImageFormat::RGBA32UI:
                    return GL_RGBA32UI;
            }

            OLO_CORE_ASSERT(false, "Unknown ImageFormat!");
            return 0;
        }

        // Whether the current GL context can accept the given compressed format.
        // BPTC (BC7) is core since GL 4.2, RGTC (BC5) since GL 3.0 — both guaranteed on
        // the engine's required 4.6 context. Still queried so a degraded context (or a
        // future lower-GL backend) falls back to uncompressed instead of erroring.
        [[nodiscard("Store this!")]] static bool IsCompressionSupported(TextureCompressionFormat format)
        {
            switch (format)
            {
                case TextureCompressionFormat::BC7:
                    return (GLAD_GL_VERSION_4_2 != 0) || (GLAD_GL_ARB_texture_compression_bptc != 0);
                case TextureCompressionFormat::BC6H:
                case TextureCompressionFormat::BC6HSigned:
                    // Same BPTC feature as BC7 (both are core since GL 4.2).
                    return (GLAD_GL_VERSION_4_2 != 0) || (GLAD_GL_ARB_texture_compression_bptc != 0);
                case TextureCompressionFormat::BC5:
                case TextureCompressionFormat::BC4:
                    return (GLAD_GL_VERSION_3_0 != 0) || (GLAD_GL_ARB_texture_compression_rgtc != 0);
                case TextureCompressionFormat::None:
                    return false;
            }
            return false;
        }

    } // namespace Utils

    namespace
    {
        // Min filter for a 2D texture, given whether its format is integer and
        // whether its mip chain actually holds data. Extracted because the
        // inline form was a nested conditional in two places — see
        // IsIntegerFormat (integer formats MUST be NEAREST or they sample as
        // zero) and OpenGLTexture2D::m_MipsPopulated (allocated levels are not
        // written levels).
        [[nodiscard("Store this!")]] GLint SelectMinFilter(bool integerFormat, bool mipsUsable) noexcept
        {
            if (integerFormat)
                return mipsUsable ? GL_NEAREST_MIPMAP_NEAREST : GL_NEAREST;
            return mipsUsable ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR;
        }
    } // namespace

    u32 OpenGLTexture2D::CalculateFullMipCount(u32 width, u32 height)
    {
        return static_cast<u32>(std::floor(std::log2(static_cast<f64>(std::max(width, height))))) + 1;
    }

    void OpenGLTexture2D::CreateStorage()
    {
        const auto sampleCount = std::max(m_Specification.Samples, 1u);
        const bool multisampled = sampleCount > 1u;

        glCreateTextures(multisampled ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D, 1, &m_RendererID);
        m_RHIHandle.Sync(RHI::ResourceKind::Texture, m_RendererID, RHI::Backend::OpenGL);

        if (multisampled)
        {
            glTextureStorage2DMultisample(m_RendererID,
                                          static_cast<GLsizei>(sampleCount),
                                          m_InternalFormat,
                                          static_cast<GLsizei>(m_Width),
                                          static_cast<GLsizei>(m_Height),
                                          GL_FALSE);
        }
        else
        {
            glTextureStorage2D(m_RendererID,
                               static_cast<GLsizei>(m_MipLevels),
                               m_InternalFormat,
                               static_cast<GLsizei>(m_Width),
                               static_cast<GLsizei>(m_Height));
        }
    }

    OpenGLTexture2D::OpenGLTexture2D(const TextureSpecification& specification)
        : m_Specification(specification), m_Width(m_Specification.Width), m_Height(m_Specification.Height)
    {
        OLO_PROFILE_FUNCTION();

        // Block-compressed formats have no population path through the spec ctor: it would
        // allocate empty compressed storage and report IsLoaded, producing a garbage
        // texture. They MUST be created via the CompressedTextureImage overload.
        if (IsCompressedFormat(m_Specification.Format))
        {
            OLO_CORE_ERROR("OpenGLTexture2D: block-compressed format {} cannot be created from a TextureSpecification — use the CompressedTextureImage overload",
                           static_cast<u32>(m_Specification.Format));
            m_RendererID = 0;
            m_RHIHandle.Sync(RHI::ResourceKind::Texture, m_RendererID, RHI::Backend::OpenGL);
            m_IsLoaded = false;
            return;
        }

        m_Specification.Samples = std::max(m_Specification.Samples, 1u);
        m_InternalFormat = Utils::OloEngineImageFormatToGLInternalFormat(m_Specification.Format, m_Specification.SRGB);
        m_DataFormat = Utils::OloEngineImageFormatToGLDataFormat(m_Specification.Format);

        if (m_Specification.Samples > 1u)
        {
            m_Specification.GenerateMips = false;
            m_Specification.MipLevels = 1u;
            m_MipLevels = 1u;
        }
        else if (m_Specification.MipLevels > 0)
        {
            m_MipLevels = m_Specification.MipLevels;
        }
        else if (m_Specification.GenerateMips)
        {
            m_MipLevels = CalculateFullMipCount(m_Width, m_Height);
        }
        else
        {
            m_MipLevels = 1;
        }

        CreateStorage();

        // Every allocated level, every sample (#1342): this used to count the base level
        // only, so a mipped render target read a quarter light.
        const sizet textureMemory = static_cast<sizet>(
            RendererMemoryFormat::ImageBytes(m_Specification.Format, m_Width, m_Height, m_MipLevels, 1u, m_Specification.Samples)
                .value_or(0));
        // Track GPU memory allocation
        OLO_TRACK_GPU_ALLOC(this,
                            textureMemory,
                            RendererMemoryTracker::ResourceType::Texture2D,
                            "OpenGL Texture2D (spec)");
        RendererMemory::BindBackingResourceHandle(this, RHI::HashKey(m_RHIHandle.Get()));

        // Register with GPU Resource Inspector
        GPUResourceInspector::GetInstance().RegisterTexture(m_RendererID, "Texture2D (spec)", "Texture2D");

        if (m_Specification.Samples == 1u)
        {
            // An integer-format texture is INCOMPLETE under a linear filter and
            // then samples as zero (texelFetch included) — see IsIntegerFormat.
            const bool integerFormat = IsIntegerFormat(m_Specification.Format);
            // NOTE: Texture Wrapping
            // Mipmap filters only once the chain HOLDS data — see
            // m_MipsPopulated. Allocated-but-unwritten levels sample as
            // undefined content, not as an incomplete texture, so this would
            // otherwise minify against garbage after a Resize().
            const bool useMips = m_MipLevels > 1u && m_MipsPopulated;
            glTextureParameteri(m_RendererID, GL_TEXTURE_MIN_FILTER,
                                SelectMinFilter(integerFormat, useMips));
            glTextureParameteri(m_RendererID, GL_TEXTURE_MAG_FILTER,
                                integerFormat ? GL_NEAREST : GL_LINEAR);

            // NOTE: Texture Filtering
            glTextureParameteri(m_RendererID, GL_TEXTURE_WRAP_S, GL_REPEAT);
            glTextureParameteri(m_RendererID, GL_TEXTURE_WRAP_T, GL_REPEAT);
        }

        m_IsLoaded = true;
    }

    OpenGLTexture2D::OpenGLTexture2D(const std::string& path, bool srgb, const std::string& identityPath)
    {
        OLO_PROFILE_FUNCTION();

        // Stash the sRGB choice on the spec so InvalidateImpl picks the right
        // GL internal format. Reusing m_Specification.SRGB keeps the path-load
        // and spec constructors converging on a single source of truth.
        m_Specification.SRGB = srgb;

        int width = 0;
        int height = 0;
        int channels = 0;
        // Use the THREAD-LOCAL flip setter. Once stbi_set_flip_vertically_on_load_thread
        // has been called anywhere in this thread (e.g. from CreatePackedMetallicRoughnessTexture's
        // LoadSingleChannelImage), the thread-local override is permanently latched and the
        // *global* setter via stbi_set_flip_vertically_on_load() is silently ignored — which
        // produced the long-running "second Model load has un-flipped textures" bug. Setting
        // the thread-local explicitly here makes the load deterministic regardless of any
        // prior calls.
        ::stbi_set_flip_vertically_on_load_thread(1);
        stbi_uc* data = nullptr;
        {
            OLO_PROFILE_SCOPE("stbi_load - OpenGLTexture2D::OpenGLTexture2D(const std::string&)");
            data = ::stbi_load(path.c_str(), &width, &height, &channels, 0);
        }
        ::stbi_set_flip_vertically_on_load_thread(0); // reset thread-local flag to avoid polluting later stbi calls

        if (!data)
        {
            OLO_CORE_ERROR("Image texture data is null! Failed to load: '{}'", path);
            ::stbi_image_free(data);
            return;
        }

        (void)InvalidateImpl(identityPath.empty() ? path : identityPath, static_cast<u32>(width), static_cast<u32>(height), data, static_cast<u32>(channels));

        ::stbi_image_free(data);
    }

    OpenGLTexture2D::OpenGLTexture2D(const DecodedImage& image, bool srgb, bool generateMips, std::string_view identityPath,
                                     bool preserveAlphaCoverage)
    {
        m_DecodeSceneColor = srgb;
        m_Specification.SRGB = srgb;
        m_Specification.GenerateMips = generateMips;
        m_AlphaCoverageCutoff = preserveAlphaCoverage ? 0.5f : 0.0f;
        (void)InvalidateImpl(identityPath, image.Width, image.Height, image.Pixels.GetData(), image.Channels);
    }

    bool OpenGLTexture2D::Reload()
    {
        OLO_PROFILE_FUNCTION();

        if (m_DecodeSceneColor)
        {
            DecodedImage image;
            return DecodeReloadSource(image) && ApplyReload(image);
        }

        // Cooked block-compressed containers (.olotex) are build artifacts, not
        // hand-edited live assets, and InvalidateImpl only knows the uncompressed
        // upload path — refuse so the caller replaces the object instead.
        if (IsCompressedFormat(m_Specification.Format))
            return false;

        if (m_Path.IsEmpty())
            return false;

        // m_Path is the texture's *identity*, not necessarily something this process
        // can open — the asset system stores a project-relative spelling. The shared
        // helper resolves it (and logs if it can't); see its comment for #1067.
        const std::filesystem::path readPath = ResolveStoredSourcePath(m_Path.ToView());
        if (readPath.empty())
            return false;

        const std::string readPathString = readPath.string();

        int width = 0;
        int height = 0;
        int channels = 0;
        // Match the path constructor's thread-local flip handling exactly (see the
        // long comment there) so a reloaded texture isn't vertically mirrored.
        ::stbi_set_flip_vertically_on_load_thread(1);
        stbi_uc* data = nullptr;
        {
            OLO_PROFILE_SCOPE("stbi_load - OpenGLTexture2D::Reload");
            data = ::stbi_load(readPathString.c_str(), &width, &height, &channels, 0);
        }
        ::stbi_set_flip_vertically_on_load_thread(0);

        if (!data)
        {
            OLO_CORE_ERROR("OpenGLTexture2D::Reload: failed to re-read texture '{}' (from '{}')", m_Path.ToView(), readPathString);
            return false;
        }

        // InvalidateImpl tears down the previous GL texture (its re-entrancy guard) and
        // uploads the new data onto this same object. m_RendererID changes, but the
        // Ref<Texture2D> does not — every consumer picks up the new pixels on next bind.
        const bool reloaded = InvalidateImpl(m_Path.ToView(), static_cast<u32>(width), static_cast<u32>(height), data, static_cast<u32>(channels));

        ::stbi_image_free(data);
        return reloaded;
    }

    OpenGLTexture2D::OpenGLTexture2D(const CompressedTextureImage& image)
    {
        OLO_PROFILE_FUNCTION();

        if (!image.IsValid())
        {
            OLO_CORE_ERROR("OpenGLTexture2D: invalid CompressedTextureImage");
            return;
        }

        m_Width = image.Width;
        m_Height = image.Height;
        m_Path = image.SourcePath; // so GetPath() works (pack serializer re-reads the .olotex)
        m_Specification.Width = image.Width;
        m_Specification.Height = image.Height;
        m_Specification.SRGB = image.SRGB;
        switch (image.Format)
        {
            case TextureCompressionFormat::BC5:
                m_Specification.Format = ImageFormat::BC5;
                break;
            case TextureCompressionFormat::BC4:
                m_Specification.Format = ImageFormat::BC4;
                break;
            case TextureCompressionFormat::BC6H:
                m_Specification.Format = ImageFormat::BC6H;
                break;
            case TextureCompressionFormat::BC6HSigned:
                m_Specification.Format = ImageFormat::BC6HS;
                break;
            case TextureCompressionFormat::BC7:
            case TextureCompressionFormat::None:
            default:
                m_Specification.Format = ImageFormat::BC7;
                break;
        }
        m_CompressedHasAlpha = image.HasAlpha;
        m_MipLevels = image.MipLevels();
        m_Specification.MipLevels = m_MipLevels;
        m_Specification.GenerateMips = m_MipLevels > 1u;

        // Fallback: on a context without the required compressed-format support, decode
        // the mip chain on the CPU and upload uncompressed so rendering still works.
        if (!Utils::IsCompressionSupported(image.Format))
        {
            const char* formatName = image.Format == TextureCompressionFormat::BC5   ? "BC5/RGTC"
                                     : image.Format == TextureCompressionFormat::BC4 ? "BC4/RGTC"
                                     : IsBC6H(image.Format)                          ? "BC6H/BPTC"
                                                                                     : "BC7/BPTC";
            OLO_CORE_WARN("OpenGLTexture2D: driver lacks {} support — falling back to uncompressed (RGBA8, or RGBA16F for BC6H HDR)", formatName);
            UploadDecompressedFallback(image);
            return;
        }

        // Reuse the single ImageFormat->GL internal-format mapping (m_Specification.Format
        // is already BC7/BC5) rather than a second parallel switch.
        m_InternalFormat = Utils::OloEngineImageFormatToGLInternalFormat(m_Specification.Format, image.SRGB);
        m_DataFormat = 0; // compressed: no client pixel format

        glCreateTextures(GL_TEXTURE_2D, 1, &m_RendererID);
        m_RHIHandle.Sync(RHI::ResourceKind::Texture, m_RendererID, RHI::Backend::OpenGL);
        glTextureStorage2D(m_RendererID, static_cast<GLsizei>(m_MipLevels), m_InternalFormat,
                           static_cast<GLsizei>(m_Width), static_cast<GLsizei>(m_Height));

        sizet totalBytes = 0;
        bool baseLevelUploaded = false;
        for (u32 level = 0; level < m_MipLevels; ++level)
        {
            const u32 mipWidth = std::max(1u, m_Width >> level);
            const u32 mipHeight = std::max(1u, m_Height >> level);
            const TArray64<u8>& blocks = image.Mips[level];

            const sizet expected = TextureCompression::MipByteSize(image.Format, mipWidth, mipHeight);
            if (blocks.Num() != expected)
            {
                OLO_CORE_ERROR("OpenGLTexture2D: mip {} size {} != expected {} — skipping upload", level, blocks.Num(), expected);
                continue;
            }

            glCompressedTextureSubImage2D(m_RendererID, static_cast<GLint>(level), 0, 0,
                                          static_cast<GLsizei>(mipWidth), static_cast<GLsizei>(mipHeight),
                                          m_InternalFormat, static_cast<GLsizei>(blocks.Num()), blocks.GetData());
            totalBytes += blocks.Num();
            if (level == 0)
                baseLevelUploaded = true;
        }

        OLO_TRACK_GPU_ALLOC(this, totalBytes, RendererMemoryTracker::ResourceType::Texture2D, "OpenGL Texture2D (compressed)");
        RendererMemory::BindBackingResourceHandle(this, RHI::HashKey(m_RHIHandle.Get()));
        GPUResourceInspector::GetInstance().RegisterTexture(m_RendererID, "Texture2D (compressed)", "Texture2D");

        glTextureParameteri(m_RendererID, GL_TEXTURE_MIN_FILTER, m_MipLevels > 1u ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
        glTextureParameteri(m_RendererID, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTextureParameteri(m_RendererID, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTextureParameteri(m_RendererID, GL_TEXTURE_WRAP_T, GL_REPEAT);

        // RGTC1 stores one channel and samples (R, 0, 0, 1). The cook only ever picks
        // BC4 for data whose G and B ALREADY equalled R (TextureCompression::
        // AnalyzeChannels measures that), so replicating red across the three colour
        // channels makes the substitution invisible to every shader. DecodeToRGBA8
        // does the same thing on the CPU side, deliberately.
        if (image.Format == TextureCompressionFormat::BC4)
        {
            glTextureParameteri(m_RendererID, GL_TEXTURE_SWIZZLE_G, GL_RED);
            glTextureParameteri(m_RendererID, GL_TEXTURE_SWIZZLE_B, GL_RED);
            glTextureParameteri(m_RendererID, GL_TEXTURE_SWIZZLE_A, GL_ONE);
        }

        // Require the base level (mip 0) specifically — a texture whose full-resolution
        // level never uploaded is unusable even if a smaller mip happened to succeed, so a
        // truncated/mismatched blob must not masquerade as a successfully loaded texture.
        m_IsLoaded = baseLevelUploaded;
        if (!m_IsLoaded)
            OLO_CORE_ERROR("OpenGLTexture2D: compressed upload did not produce a valid base mip level");
    }

    void OpenGLTexture2D::UploadDecompressedFallback(const CompressedTextureImage& image)
    {
        // Every cooked level is decoded and uploaded as it was cooked, NOT
        // regenerated from level 0: a cooked alpha cutout's chain is
        // coverage-preserving and shorter than a full one (#1453), and
        // glGenerateTextureMipmap would replace it with the box chain that thins.
        //
        // BC6H is HDR: decode to RGBA float and upload as RGBA16F so the fallback
        // keeps the high dynamic range (an 8-bit fallback would clip/band it).
        const bool hdr = IsBC6H(image.Format);
        m_MipLevels = image.MipLevels();
        // Keep m_Specification.Format as the compressed identity (BC7/BC5/BC4/BC6H) —
        // the physical GL upload format lives in m_InternalFormat/m_DataFormat. Overwriting
        // it with RGBA8 would defeat HasAlphaChannel() (an opaque BC7 / BC5 normal would then
        // report alpha and mis-sort into the transparent pass), unguard Resize/SetData/
        // SubImage, and make the asset-pack serializer treat the texture as uncompressed.
        m_Specification.MipLevels = m_MipLevels;
        m_Specification.GenerateMips = m_MipLevels > 1u;
        m_InternalFormat = hdr ? GL_RGBA16F : (image.SRGB ? GL_SRGB8_ALPHA8 : GL_RGBA8);
        m_DataFormat = GL_RGBA;

        glCreateTextures(GL_TEXTURE_2D, 1, &m_RendererID);
        m_RHIHandle.Sync(RHI::ResourceKind::Texture, m_RendererID, RHI::Backend::OpenGL);
        glTextureStorage2D(m_RendererID, static_cast<GLsizei>(m_MipLevels), m_InternalFormat,
                           static_cast<GLsizei>(m_Width), static_cast<GLsizei>(m_Height));

        sizet totalBytes = 0;
        for (u32 level = 0; level < m_MipLevels; ++level)
        {
            u32 w = 0;
            u32 h = 0;
            bool decoded = false;
            if (hdr)
            {
                TArray64<f32> rgbaF;
                decoded = TextureCompression::DecodeToRGBAFloat(image, level, rgbaF, w, h) && !rgbaF.IsEmpty();
                if (decoded)
                {
                    glTextureSubImage2D(m_RendererID, static_cast<GLint>(level), 0, 0, static_cast<GLsizei>(w),
                                        static_cast<GLsizei>(h), GL_RGBA, GL_FLOAT, rgbaF.GetData());
                    totalBytes += static_cast<sizet>(rgbaF.Num()) * sizeof(u16); // stored as half floats
                }
            }
            else
            {
                TArray64<u8> rgba;
                decoded = TextureCompression::DecodeToRGBA8(image, level, rgba, w, h) && !rgba.IsEmpty();
                if (decoded)
                {
                    const Utils::GLUnpackAlignmentScope unpackAlignment;
                    glTextureSubImage2D(m_RendererID, static_cast<GLint>(level), 0, 0, static_cast<GLsizei>(w),
                                        static_cast<GLsizei>(h), GL_RGBA, GL_UNSIGNED_BYTE, rgba.GetData());
                    totalBytes += static_cast<sizet>(rgba.Num());
                }
            }
            if (!decoded)
            {
                // A level left unwritten samples undefined texels at the distance
                // that selects it. Refuse the texture, as the Vulkan twin does.
                OLO_CORE_ERROR("OpenGLTexture2D: fallback decode of mip {} of {} failed — not loaded", level,
                               m_MipLevels);
                return;
            }
        }
        m_MipsPopulated = m_MipLevels > 1u;

        OLO_TRACK_GPU_ALLOC(this, totalBytes, RendererMemoryTracker::ResourceType::Texture2D,
                            hdr ? "OpenGL Texture2D (BC6H-fallback)" : "OpenGL Texture2D (compressed-fallback)");
        RendererMemory::BindBackingResourceHandle(this, RHI::HashKey(m_RHIHandle.Get()));
        GPUResourceInspector::GetInstance().RegisterTexture(
            m_RendererID, hdr ? "Texture2D (BC6H-fallback)" : "Texture2D (compressed-fallback)", "Texture2D");

        glTextureParameteri(m_RendererID, GL_TEXTURE_MIN_FILTER, m_MipLevels > 1u ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
        glTextureParameteri(m_RendererID, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTextureParameteri(m_RendererID, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTextureParameteri(m_RendererID, GL_TEXTURE_WRAP_T, GL_REPEAT);

        m_IsLoaded = true;
    }

    OpenGLTexture2D::~OpenGLTexture2D()
    {
        OLO_PROFILE_FUNCTION();
        // Resident until the deferred delete runs: counted as retiring (#1342).
        const u64 retireTicket = OLO_TRACK_RETIRE(this);

        // Unregister from GPU Resource Inspector
        GPUResourceInspector::GetInstance().UnregisterResource(m_RendererID);

        // Both lifecycle calls, through the one helper every texture destructor
        // shares — see Utils::RetireTextureViews for why there are two of them
        // and why the helper is noexcept.
        //
        // ADR 0011 amendment (22) says every site that recreates a resource's
        // storage owes BOTH calls. Originally only two hand-written sites paid it
        // (SSAO's noise texture and the colour-grading LUT), so every framebuffer
        // RESIZE — which recreates every attachment — left live views pointing at
        // deleted objects. Sampling a dead bindless handle is undefined behaviour,
        // not a black read: observed as a flickering viewport and a hard crash on
        // resize once enough passes held persistent views.
        //
        // Wiring it into the texture lifecycle here is what makes it automatic
        // rather than a rule every future call site has to remember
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

        if (m_PBO[0] != 0u)
        {
            GLuint pbo0 = m_PBO[0];
            GLuint pbo1 = m_PBO[1];
            FrameResourceManager::Get().SubmitForDeletion([pbo0, pbo1]()
                                                          { GLuint pbos[2] = { pbo0, pbo1 }; glDeleteBuffers(2, pbos); });
        }
    }

    void OpenGLTexture2D::Resize(u32 width, u32 height)
    {
        OLO_PROFILE_FUNCTION();

        // Block-compressed textures carry no re-uploadable client data — a resize would
        // recreate empty compressed storage (undefined mips). Reject rather than corrupt.
        if (IsCompressedFormat(m_Specification.Format))
        {
            OLO_CORE_ERROR("OpenGLTexture2D::Resize: not supported for block-compressed textures");
            return;
        }

        if (width == 0 || height == 0)
        {
            OLO_CORE_WARN("OpenGLTexture2D::Resize: Invalid dimensions {}x{}", width, height);
            return;
        }

        // Retire the old storage: it stays resident next to the new one until the
        // deferred delete runs, and the report counts both (#1342).
        const u64 retireTicket = OLO_TRACK_RETIRE(this);
        GPUResourceInspector::GetInstance().UnregisterResource(m_RendererID);
        CommandDispatch::InvalidateTextureBinding(m_RHIHandle.Get());
        // Heap descriptors dangle across a storage recreate — see the note in the
        // destructor above. Both calls, always, at every lifecycle site.
        RHI::DescriptorHeap::Get().RetireResource(m_RHIHandle.Get());

        u32 oldId = m_RendererID;
        FrameResourceManager::Get().SubmitForDeletion([oldId, retireTicket]()
                                                      {
                                                          glDeleteTextures(1, &oldId);
                                                          OLO_TRACK_RELEASE_RETIRED(retireTicket); });

        m_Width = width;
        m_Height = height;
        m_Specification.Width = width;
        m_Specification.Height = height;
        // Fresh storage below: whatever the old object had generated is gone,
        // and nothing regenerates here (there is no level-0 data to generate
        // FROM). The filter selection reads this to avoid claiming mips.
        m_MipsPopulated = false;

        // Recalculate mip count if auto
        if (m_Specification.Samples > 1u)
        {
            m_Specification.GenerateMips = false;
            m_Specification.MipLevels = 1u;
            m_MipLevels = 1u;
        }
        else if (m_Specification.MipLevels > 0)
        {
            m_MipLevels = m_Specification.MipLevels;
        }
        else if (m_Specification.GenerateMips)
        {
            m_MipLevels = CalculateFullMipCount(m_Width, m_Height);
        }
        else
        {
            m_MipLevels = 1;
        }

        CreateStorage();

        // Re-track: the new storage, every level and sample (#1342).
        const sizet textureMemory = static_cast<sizet>(
            RendererMemoryFormat::ImageBytes(m_Specification.Format, m_Width, m_Height, m_MipLevels, 1u, m_Specification.Samples)
                .value_or(0));
        OLO_TRACK_GPU_ALLOC(this, textureMemory, RendererMemoryTracker::ResourceType::Texture2D, "OpenGL Texture2D (resized)");
        RendererMemory::BindBackingResourceHandle(this, RHI::HashKey(m_RHIHandle.Get()));
        GPUResourceInspector::GetInstance().RegisterTexture(m_RendererID, "Texture2D (resized)", "Texture2D");

        if (m_Specification.Samples == 1u)
        {
            // Keep the integer-format NEAREST rule across a resize too — see
            // IsIntegerFormat; a linear filter here re-breaks the texture.
            const bool integerFormat = IsIntegerFormat(m_Specification.Format);
            // Reapply sampler state
            // Resize() recreated storage above and did NOT regenerate the
            // chain, so m_MipsPopulated is false here until something uploads
            // and generates again — see the member's note.
            const bool useMips = m_MipLevels > 1u && m_MipsPopulated;
            glTextureParameteri(m_RendererID, GL_TEXTURE_MIN_FILTER,
                                SelectMinFilter(integerFormat, useMips));
            glTextureParameteri(m_RendererID, GL_TEXTURE_MAG_FILTER,
                                integerFormat ? GL_NEAREST : GL_LINEAR);
            glTextureParameteri(m_RendererID, GL_TEXTURE_WRAP_S, GL_REPEAT);
            glTextureParameteri(m_RendererID, GL_TEXTURE_WRAP_T, GL_REPEAT);
        }

        m_IsLoaded = true;
    }

    bool OpenGLTexture2D::HasImmutableStorage() const
    {
        if (m_RendererID == 0u || !m_RHIHandle.Get().IsValid())
        {
            return false;
        }
        GLint immutable = GL_FALSE;
        glGetTextureParameteriv(m_RendererID, GL_TEXTURE_IMMUTABLE_FORMAT, &immutable);
        bool ok = (immutable == GL_TRUE);
        for (GLenum error = glGetError(); error != GL_NO_ERROR; error = glGetError())
        {
            OLO_CORE_ERROR("OpenGLTexture2D: storage check failed with GL error {}", error);
            ok = false;
        }
        return ok;
    }

    bool OpenGLTexture2D::TrySetData(void* const data, const u32 size)
    {
        // Attribute errors to this upload, without silently swallowing an earlier
        // caller's error.
        for (GLenum error = glGetError(); error != GL_NO_ERROR; error = glGetError())
            OLO_CORE_WARN("OpenGLTexture2D: GL error {} preceded a checked upload", error);
        // glTextureStorage2D that ran out of memory leaves a texture with no immutable
        // storage, and its error was raised at creation: ask the texture itself.
        if (!HasImmutableStorage())
        {
            OLO_CORE_ERROR("OpenGLTexture2D: checked upload to a texture without storage");
            return false;
        }
        // The uploads SetData refuses with only a log line.
        if (!data || IsCompressedFormat(m_Specification.Format) || m_Specification.Samples > 1u)
        {
            OLO_CORE_ERROR("OpenGLTexture2D: checked upload refused (no data, a compressed format or a multisample texture)");
            return false;
        }
        bool succeeded = SetDataImpl(data, size);
        for (GLenum error = glGetError(); error != GL_NO_ERROR; error = glGetError())
        {
            OLO_CORE_ERROR("OpenGLTexture2D: checked upload failed with GL error {}", error);
            succeeded = false;
        }
        return succeeded;
    }

    void OpenGLTexture2D::SetData(void* const data, const u32 size)
    {
        (void)SetDataImpl(data, size);
    }

    bool OpenGLTexture2D::SetDataImpl(void* const data, const u32 size)
    {
        OLO_PROFILE_FUNCTION();

        if (IsCompressedFormat(m_Specification.Format))
        {
            OLO_CORE_ERROR("OpenGLTexture2D::SetData: not supported for block-compressed textures (upload via the CompressedTextureImage ctor)");
            return false;
        }

        if (m_Specification.Samples > 1u)
        {
            OLO_CORE_ERROR("OpenGLTexture2D::SetData: multisample textures do not support data uploads");
            return false;
        }

        // Calculate bytes per pixel based on the texture's image format
        u32 bpp = 4; // Default to RGBA8
        GLenum dataType = GL_UNSIGNED_BYTE;

        switch (m_Specification.Format)
        {
            case ImageFormat::R8:
                bpp = 1;
                dataType = GL_UNSIGNED_BYTE;
                break;
            case ImageFormat::R8UI:
                bpp = 1;
                dataType = GL_UNSIGNED_BYTE;
                break;
            case ImageFormat::R16UI:
                bpp = 2;
                dataType = GL_UNSIGNED_SHORT;
                break;
            case ImageFormat::RG8:
                bpp = 2;
                dataType = GL_UNSIGNED_BYTE;
                break;
            case ImageFormat::RG16UI:
                bpp = 4;
                dataType = GL_UNSIGNED_SHORT;
                break;
            case ImageFormat::RG16F:
                bpp = 8; // Upload as GL_FLOAT (2 * 4 bytes), OpenGL converts to half-float
                dataType = GL_FLOAT;
                break;
            case ImageFormat::RGB8:
                bpp = 3;
                dataType = GL_UNSIGNED_BYTE;
                break;
            case ImageFormat::RGBA8:
                bpp = 4;
                dataType = GL_UNSIGNED_BYTE;
                break;
            case ImageFormat::RGBA16F:
                bpp = 16; // Upload as GL_FLOAT (4 * 4 bytes), OpenGL converts to half-float
                dataType = GL_FLOAT;
                break;
            case ImageFormat::R32F:
                bpp = 4;
                dataType = GL_FLOAT;
                break;
            case ImageFormat::R32I:
                // Without this the default arm leaves GL_UNSIGNED_BYTE. bpp is
                // 4 either way, so the size assert below still passes and the
                // upload silently reinterprets the data.
                bpp = 4;
                dataType = GL_INT;
                break;
            case ImageFormat::R32UI:
                bpp = 4;
                dataType = GL_UNSIGNED_INT;
                break;
            case ImageFormat::RG32F:
                bpp = 8;
                dataType = GL_FLOAT;
                break;
            case ImageFormat::RGB32F:
                bpp = 12;
                dataType = GL_FLOAT;
                break;
            case ImageFormat::RGBA32F:
                bpp = 16;
                dataType = GL_FLOAT;
                break;
            case ImageFormat::RGBA32UI:
                bpp = 16;
                dataType = GL_UNSIGNED_INT;
                break;
            default:
                break;
        }

        OLO_CORE_ASSERT(size == m_Width * m_Height * bpp, "Data must be entire texture! Expected: {}, Got: {}", m_Width * m_Height * bpp, size);

        // The assert above says the caller's buffer is TIGHTLY packed, and GL's
        // default unpack alignment is 4 — so an RGB8 row whose byte count is not
        // a multiple of 4 would be read with a padded stride and the image would
        // come out sheared. Unlike the readback's mirror of this, it raises no GL
        // error at all: the upload simply succeeds with the wrong pixels.
        const Utils::GLUnpackAlignmentScope unpackAlignment;

        for (GLenum error = glGetError(); error != GL_NO_ERROR; error = glGetError())
            OLO_CORE_WARN("OpenGLTexture2D: GL error {} preceded SetData", error);

        // Streaming path: route the upload through a double-buffered PBO ring so the
        // CPU copy and the GPU DMA overlap instead of stalling the render thread.
        bool uploadedViaPbo = false;
        if (m_Specification.Streaming && m_Specification.Samples <= 1u && data)
        {
            if (m_PBO[0] == 0u || m_PBOCapacity != size)
            {
                if (m_PBO[0] == 0u)
                    glCreateBuffers(2, m_PBO);
                glNamedBufferData(m_PBO[0], static_cast<GLsizeiptr>(size), nullptr, GL_STREAM_DRAW);
                glNamedBufferData(m_PBO[1], static_cast<GLsizeiptr>(size), nullptr, GL_STREAM_DRAW);
                m_PBOCapacity = size;
            }

            m_PBOIndex = (m_PBOIndex + 1u) & 1u;
            const GLuint pbo = m_PBO[m_PBOIndex];

            // Orphan + map UNSYNCHRONIZED so the driver hands back fresh storage
            // without waiting on any in-flight DMA from the previous frame.
            glNamedBufferData(pbo, static_cast<GLsizeiptr>(size), nullptr, GL_STREAM_DRAW);
            if (void* ptr = glMapNamedBufferRange(pbo, 0, static_cast<GLsizeiptr>(size),
                                                  GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT | GL_MAP_UNSYNCHRONIZED_BIT))
            {
                std::memcpy(ptr, data, size);
                if (glUnmapNamedBuffer(pbo) == GL_TRUE)
                {
                    // glTextureSubImage2D sources from the bound GL_PIXEL_UNPACK_BUFFER when
                    // the data pointer is a (null) buffer offset. Restore the binding to 0 after.
                    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo);
                    glTextureSubImage2D(m_RendererID, 0, 0, 0, static_cast<int>(m_Width), static_cast<int>(m_Height), m_DataFormat, dataType, nullptr);
                    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
                    uploadedViaPbo = true;
                }
            }
            // Map or unmap failed — fall through to the direct (client-memory) upload below.
        }

        if (!uploadedViaPbo)
        {
            glTextureSubImage2D(m_RendererID, 0, 0, 0, static_cast<int>(m_Width), static_cast<int>(m_Height), m_DataFormat, dataType, data);
        }

        bool baseUploadOk = true;
        for (GLenum error = glGetError(); error != GL_NO_ERROR; error = glGetError())
        {
            OLO_CORE_ERROR("OpenGLTexture2D: base level upload failed with GL error {}", error);
            baseUploadOk = false;
        }
        if (!baseUploadOk)
        {
            return false;
        }

        if (m_MipLevels > 1u)
        {
            return PopulateMipChain(data);
        }
        return true;
    }

    bool OpenGLTexture2D::UsesAlphaCoverageChain() const
    {
        return m_AlphaCoverageCutoff > 0.0f && m_MipLevels > 1u && m_Specification.Samples <= 1u &&
               m_Specification.Format == ImageFormat::RGBA8;
    }

    bool OpenGLTexture2D::PopulateMipChain(const void* level0)
    {
        if (m_RendererID == 0u || !m_RHIHandle.Get().IsValid())
        {
            return false;
        }

        for (GLenum error = glGetError(); error != GL_NO_ERROR; error = glGetError())
            OLO_CORE_WARN("OpenGLTexture2D: GL error {} preceded mip generation", error);

        if (!HasImmutableStorage())
        {
            OLO_CORE_ERROR("OpenGLTexture2D: mip generation refused for a texture without storage");
            return false;
        }

        if (m_MipLevels <= 1u)
        {
            return true;
        }

        if (UsesAlphaCoverageChain() && level0 != nullptr)
        {
            // The alpha-tested chain is built on the CPU, because matching each
            // level to level 0 needs every level's alpha ranked (AlphaCoverageMips.h).
            // The chain is the same for every cutoff; the cutoff only says
            // whether this texture has coverage to keep.
            const std::span<const u8> base{ static_cast<const u8*>(level0), static_cast<sizet>(m_Width) * m_Height * 4u };
            const AlphaCoverageMips::Chain chain =
                AlphaCoverageMips::Build(base, m_Width, m_Height, m_MipLevels, m_Specification.SRGB,
                                         AlphaCoverageMips::HasPartialCoverage(base, m_AlphaCoverageCutoff));
            const Utils::GLUnpackAlignmentScope unpackAlignment;
            for (i32 i = 0; i < chain.Levels.Num(); ++i)
            {
                const AlphaCoverageMips::Level& level = chain.Levels[i];
                glTextureSubImage2D(m_RendererID, i + 1, 0, 0, static_cast<GLsizei>(level.Width),
                                    static_cast<GLsizei>(level.Height), GL_RGBA, GL_UNSIGNED_BYTE,
                                    chain.Bytes.GetData() + level.Offset);
            }
        }
        else
        {
            if (IsIntegerFormat(m_Specification.Format))
            {
                // OpenGL 4.6 §8.14.4 forbids glGenerateTextureMipmap on integer formats
                // (GL_INVALID_OPERATION); some drivers silently ignore it, so reject
                // explicitly for cross-driver consistency.
                OLO_CORE_ERROR("OpenGLTexture2D: mip generation is not supported for integer format {}",
                               static_cast<u32>(m_Specification.Format));
                return false;
            }
            glGenerateTextureMipmap(m_RendererID);
        }

        bool succeeded = true;
        for (GLenum error = glGetError(); error != GL_NO_ERROR; error = glGetError())
        {
            OLO_CORE_ERROR("OpenGLTexture2D: mip generation failed with GL error {}", error);
            succeeded = false;
        }
        if (!succeeded)
        {
            return false;
        }

        // Until a chain exists the sampler is left on a non-mipped min filter, and
        // leaving it there would sample level 0 for every footprint — the chain
        // would be correct and unused.
        glTextureParameteri(m_RendererID, GL_TEXTURE_MIN_FILTER,
                            SelectMinFilter(IsIntegerFormat(m_Specification.Format), true));
        for (GLenum error = glGetError(); error != GL_NO_ERROR; error = glGetError())
        {
            OLO_CORE_ERROR("OpenGLTexture2D: enabling mip filter failed with GL error {}", error);
            succeeded = false;
        }
        if (!succeeded)
        {
            return false;
        }

        m_MipsPopulated = true;
        return true;
    }

    bool OpenGLTexture2D::RegenerateMips()
    {
        OLO_PROFILE_FUNCTION();

        if (m_RendererID == 0u || !m_RHIHandle.Get().IsValid())
        {
            return false;
        }
        for (GLenum error = glGetError(); error != GL_NO_ERROR; error = glGetError())
            OLO_CORE_WARN("OpenGLTexture2D: GL error {} preceded RegenerateMips", error);
        if (!HasImmutableStorage())
        {
            OLO_CORE_ERROR("OpenGLTexture2D::RegenerateMips: texture '{}' has no immutable storage", m_Path.ToView());
            return false;
        }
        if (m_MipLevels <= 1u)
        {
            return true;
        }
        // A cooked texture's chain is the one it is meant to have (#1453: a
        // cutout's is coverage-preserving and capped), and on the no-BPTC
        // fallback a regenerated chain would replace it with the box chain.
        if (IsCompressedFormat(m_Specification.Format))
        {
            return true;
        }

        // The alpha-tested chain is derived from level 0 on the CPU, so a writer
        // of level 0 on the GPU (the #716 case) costs a readback here.
        if (UsesAlphaCoverageChain())
        {
            if (TArray64<u8> level0; GetData(level0, 0))
            {
                return PopulateMipChain(level0.GetData());
            }
            OLO_CORE_ERROR("OpenGLTexture2D::RegenerateMips: could not read back level 0 of '{}'; the chain falls "
                           "back to a plain box filter and will thin under its alpha test",
                           m_Path.ToView());
        }
        return PopulateMipChain(nullptr);
    }

    bool OpenGLTexture2D::TryReplaceAlphaCoveragePixels(const void* data, u32 size, f32 cutoff)
    {
        const u32 channels = m_Specification.Format == ImageFormat::RGBA8 ? 4u : m_Specification.Format == ImageFormat::RGB8 ? 3u
                                                                                                                             : 0u;
        if (!data || channels == 0u || m_Specification.Samples > 1u ||
            m_Width == 0u || m_Height == 0u || size != static_cast<u64>(m_Width) * m_Height * channels)
            return false;
        // Attribute errors to this replacement, without silently swallowing an
        // earlier caller's error. All GPU work stays on the texture owner.
        for (GLenum error = glGetError(); error != GL_NO_ERROR; error = glGetError())
            OLO_CORE_WARN("OpenGLTexture2D: GL error {} preceded a checked alpha upload", error);
        m_AlphaCoverageCutoff = AlphaCoverageMips::SanitizeCutoff(cutoff);
        const FString path = m_Path;
        bool succeeded = InvalidateImpl(path.ToView(), m_Width, m_Height, data, channels) &&
                         m_RendererID != 0u && m_RHIHandle.Get().IsValid();
        for (GLenum error = glGetError(); error != GL_NO_ERROR; error = glGetError())
        {
            OLO_CORE_ERROR("OpenGLTexture2D: checked alpha upload failed with GL error {}", error);
            succeeded = false;
        }
        m_IsLoaded = succeeded;
        return succeeded;
    }

    void OpenGLTexture2D::SetAlphaCoverageCutoff(f32 cutoff)
    {
        OLO_PROFILE_FUNCTION();

        const f32 sanitized = AlphaCoverageMips::SanitizeCutoff(cutoff);
        if (Math::BitwiseEqual(sanitized, m_AlphaCoverageCutoff))
        {
            return;
        }
        m_AlphaCoverageCutoff = sanitized;

        if (IsCompressedFormat(m_Specification.Format))
        {
            // The chain was cooked offline and there is no level 0 to rebuild it
            // from here — nor any need to: the cook gives an alpha cutout the
            // chain that holds its coverage at every cutoff (#1453), which stops
            // at CappedLevelCount levels. A LONGER chain on a texture with alpha
            // was cooked as a plain box chain (by an older cook, or because the
            // cook judged the alpha not a cutout's), and that one thins.
            if (sanitized > 0.0f && m_CompressedHasAlpha &&
                m_MipLevels > AlphaCoverageMips::CappedLevelCount(m_Width, m_Height, m_MipLevels))
            {
                OLO_CORE_WARN("OpenGLTexture2D::SetAlphaCoverageCutoff: '{}' is block-compressed with a plain {}-level "
                              "mip chain, so it thins with distance under its alpha test (cutoff {}). Re-cook it; if the "
                              "cook still does not treat it as a cutout, set 'AlphaMipChain: Coverage' in its .oloimport",
                              m_Path.ToView(), m_MipLevels, sanitized);
            }
            return;
        }
        if (!m_IsLoaded || m_RendererID == 0u || !m_Specification.GenerateMips || m_Specification.Samples > 1u ||
            m_Specification.Format != ImageFormat::RGBA8)
        {
            // No chain, or no alpha to preserve. Remembered for a later upload.
            return;
        }

        // The cutoff changes how MANY levels the texture has, not only what
        // they hold, so the storage is rebuilt from level 0 through the same
        // path a load takes. Identity survives, as it does across Reload().
        TArray64<u8> level0;
        if (!GetData(level0, 0))
        {
            OLO_CORE_ERROR("OpenGLTexture2D::SetAlphaCoverageCutoff: could not read back level 0 of '{}'; its mip "
                           "chain is unchanged and thins under its alpha test",
                           m_Path.ToView());
            return;
        }
        const FString path = m_Path;
        (void)InvalidateImpl(path.ToView(), m_Width, m_Height, level0.GetData(), 4u);
    }

    void OpenGLTexture2D::SubImage(u32 x, u32 y, u32 width, u32 height, const void* data, [[maybe_unused]] u32 dataSize)
    {
        OLO_PROFILE_FUNCTION();

        if (IsCompressedFormat(m_Specification.Format))
        {
            OLO_CORE_ERROR("OpenGLTexture2D::SubImage: not supported for block-compressed textures");
            return;
        }

        if (m_Specification.Samples > 1u)
        {
            OLO_CORE_ERROR("OpenGLTexture2D::SubImage: multisample textures do not support sub-image uploads");
            return;
        }

        if (!data || width == 0 || height == 0)
            return;

        if (width > m_Width || height > m_Height || x > m_Width - width || y > m_Height - height)
        {
            OLO_CORE_ERROR("OpenGLTexture2D::SubImage - Region ({},{} {}x{}) exceeds texture bounds ({}x{})",
                           x, y, width, height, m_Width, m_Height);
            return;
        }

        GLenum dataType = GL_UNSIGNED_BYTE;
        switch (m_Specification.Format)
        {
            case ImageFormat::RGBA32UI:
                // Without this arm the default GL_UNSIGNED_BYTE reinterprets a
                // 16-byte integer texel as four bytes — the same silent-mismatch
                // shape the R32I case below documents.
                dataType = GL_UNSIGNED_INT;
                break;
            case ImageFormat::R16UI:
                dataType = GL_UNSIGNED_SHORT;
                break;
            case ImageFormat::RG16UI:
                dataType = GL_UNSIGNED_SHORT;
                break;
            case ImageFormat::RG16F:
                dataType = GL_FLOAT;
                break;
            case ImageFormat::R32F:
            case ImageFormat::RG32F:
            case ImageFormat::RGB32F:
            case ImageFormat::RGBA32F:
                dataType = GL_FLOAT;
                break;
            case ImageFormat::RGBA16F:
                dataType = GL_FLOAT;
                break;
            case ImageFormat::R32I:
                // Integer format: the default arm would leave GL_UNSIGNED_BYTE
                // and silently reinterpret the upload.
                dataType = GL_INT;
                break;
            case ImageFormat::R32UI:
                dataType = GL_UNSIGNED_INT;
                break;
            default:
                break;
        }

        glTextureSubImage2D(
            m_RendererID, 0,
            static_cast<GLint>(x), static_cast<GLint>(y),
            static_cast<GLsizei>(width), static_cast<GLsizei>(height),
            m_DataFormat, dataType, data);
    }

    void OpenGLTexture2D::Invalidate(std::string_view path, u32 width, u32 height, const void* data, u32 channels)
    {
        OLO_PROFILE_FUNCTION();

        (void)InvalidateImpl(path, width, height, data, channels);
    }

    bool OpenGLTexture2D::InvalidateImpl(std::string_view pathView, u32 width, u32 height, const void* data, u32 channels)
    {
        OLO_PROFILE_FUNCTION();

        // Owned BEFORE m_Path is assigned: Reload() passes m_Path.ToView(), and
        // the assignment frees the buffer that view points into. Everything
        // below that read `path` then read freed memory — the inspector
        // registration stored a name of 0xDD bytes, and olo_gpu_resources
        // failed to serialise for the whole editor session.
        const std::string path(pathView);
        m_Path = path;
        OLO_CORE_TRACE("Loading texture from path: {}", m_Path.ToView());
        m_IsLoaded = true;
        m_Width = width;
        m_Height = height;
        // Mirror the decoded dimensions onto the spec so GetSpecification()
        // reports the real bitmap, not the default-constructed 1x1 spec.
        m_Specification.Width = width;
        m_Specification.Height = height;

        GLenum internalFormat = 0;
        GLenum dataFormat = 0;
        // SRGB internal formats are only defined for 3- and 4-channel color
        // textures. Single- and dual-channel data textures (heightmaps, mask
        // channels) remain linear regardless of the flag.
        const bool useSrgb = m_Specification.SRGB && (channels == 3 || channels == 4);
        switch (channels)
        {
            case 1:
                internalFormat = GL_R8;
                dataFormat = GL_RED;
                m_Specification.Format = ImageFormat::R8;
                OLO_CORE_TRACE("Texture channel count is 1. Internal format is: {}. Data Format is: {}.", internalFormat, dataFormat);
                break;
            case 2:
                internalFormat = GL_RG8;
                dataFormat = GL_RG;
                m_Specification.Format = ImageFormat::RG8;
                OLO_CORE_TRACE("Texture channel count is 2. Internal format is: {}. Data Format is: {}.", internalFormat, dataFormat);
                break;
            case 3:
                internalFormat = useSrgb ? GL_SRGB8 : GL_RGB8;
                dataFormat = GL_RGB;
                m_Specification.Format = ImageFormat::RGB8;
                OLO_CORE_TRACE("Texture channel count is 3. Internal format is: {}. Data Format is: {}.", internalFormat, dataFormat);
                break;
            case 4:
                internalFormat = useSrgb ? GL_SRGB8_ALPHA8 : GL_RGBA8;
                dataFormat = GL_RGBA;
                m_Specification.Format = ImageFormat::RGBA8;
                OLO_CORE_TRACE("Texture channel count is 4. Internal format is: {}. Data Format is: {}.", internalFormat, dataFormat);
                break;
            default:
                OLO_CORE_ERROR("Texture channel count is not within (1-4) range. Channel count: {}", channels);
                m_IsLoaded = false;
                return false;
        }

        m_InternalFormat = internalFormat;
        m_DataFormat = dataFormat;

        OLO_CORE_ASSERT(internalFormat & dataFormat, "Format not supported!");

        // Re-entrancy: InvalidateImpl runs again on an in-place reload (see Reload()).
        // glCreateTextures below overwrites m_RendererID, so release the previous
        // texture first — otherwise every reload leaks a GL texture, its tracker entry,
        // its inspector registration, and leaves a stale slot-binding cache entry.
        // Guarded on a non-zero id so the first-time path (m_RendererID == 0) is a no-op.
        if (m_RendererID != 0)
        {
            // A hot reload: old and new coexist until the deferred delete runs (#1342).
            const u64 retireTicket = OLO_TRACK_RETIRE(this);
            GPUResourceInspector::GetInstance().UnregisterResource(m_RendererID);
            CommandDispatch::InvalidateTextureBinding(m_RHIHandle.Get());
            // Heap descriptors dangle across a storage recreate — see the note in the
            // destructor above. Both calls, always, at every lifecycle site.
            RHI::DescriptorHeap::Get().RetireResource(m_RHIHandle.Get());
            u32 oldId = m_RendererID;
            FrameResourceManager::Get().SubmitForDeletion([oldId, retireTicket]()
                                                          {
                                                              glDeleteTextures(1, &oldId);
                                                              OLO_TRACK_RELEASE_RETIRED(retireTicket); });
            m_RendererID = 0;
            m_RHIHandle.Sync(RHI::ResourceKind::Texture, m_RendererID, RHI::Backend::OpenGL);
        }

        // The FULL mip chain, unless the spec opts out (issue #1441). This used to
        // allocate ONE level and then ask for GL_LINEAR_MIPMAP_LINEAR and
        // glGenerateTextureMipmap, which had nothing to fill: every file-loaded
        // texture on OpenGL minified with no mips at all, and anything that samples
        // a coarser level on purpose -- #1243's skin pore band takes a second tap
        // two mips up -- read the base level back and did nothing. The Vulkan
        // backend always built the chain, so the two backends disagreed about
        // every file texture in every scene.
        // m_Specification.MipLevels stays as the caller set it (0 = auto): an
        // explicit count there is honoured unclamped by Resize().
        m_MipLevels = m_Specification.GenerateMips ? CalculateFullMipCount(m_Width, m_Height) : 1u;
        // An alpha-tested texture stops before its levels get too small to
        // hold its coverage (AlphaCoverageMips::kMinCoarsestExtent) — when it
        // has coverage to lose at all.
        if (m_AlphaCoverageCutoff > 0.0f && channels == 4u &&
            AlphaCoverageMips::HasPartialCoverage(
                { static_cast<const u8*>(data), static_cast<sizet>(m_Width) * m_Height * 4u }, m_AlphaCoverageCutoff))
        {
            m_MipLevels = AlphaCoverageMips::CappedLevelCount(m_Width, m_Height, m_MipLevels);
        }
        m_MipsPopulated = false;

        for (GLenum error = glGetError(); error != GL_NO_ERROR; error = glGetError())
            OLO_CORE_WARN("OpenGLTexture2D: GL error {} preceded InvalidateImpl", error);

        glCreateTextures(GL_TEXTURE_2D, 1, &m_RendererID);
        m_RHIHandle.Sync(RHI::ResourceKind::Texture, m_RendererID, RHI::Backend::OpenGL);
        glTextureStorage2D(m_RendererID, static_cast<GLsizei>(m_MipLevels), internalFormat, static_cast<int>(m_Width),
                           static_cast<int>(m_Height));

        // Every allocated level, not just the base: the chain is a third more.
        sizet textureMemory = 0;
        for (u32 level = 0, w = m_Width, h = m_Height; level < m_MipLevels; ++level)
        {
            textureMemory += static_cast<sizet>(w) * h * channels;
            w = AlphaCoverageMips::NextLevelSize(w);
            h = AlphaCoverageMips::NextLevelSize(h);
        }
        // Track GPU memory allocation
        std::string textureName = "OpenGL Texture2D: " + std::string(path);
        OLO_TRACK_GPU_ALLOC(this,
                            textureMemory,
                            RendererMemoryTracker::ResourceType::Texture2D,
                            textureName);
        RendererMemory::BindBackingResourceHandle(this, RHI::HashKey(m_RHIHandle.Get()));

        // Register with GPU Resource Inspector
        GPUResourceInspector::GetInstance().RegisterTexture(m_RendererID, std::string(path), textureName);

        // NOTE: Texture Wrapping
        glTextureParameteri(m_RendererID, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

        // NOTE: Texture Filtering
        glTextureParameteri(m_RendererID, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTextureParameteri(m_RendererID, GL_TEXTURE_WRAP_T, GL_REPEAT);

        {
            // stb hands back tightly packed rows, and GL's default unpack
            // alignment is 4: an RGB8 file whose width * 3 is not a multiple of
            // 4 was read with a padded stride and came out sheared, with no GL
            // error. SetData has always scoped this; the file path did not.
            const Utils::GLUnpackAlignmentScope unpackAlignment;
            glTextureSubImage2D(m_RendererID, 0, 0, 0, static_cast<int>(m_Width), static_cast<int>(m_Height), dataFormat,
                                GL_UNSIGNED_BYTE, data);
        }
        // The min filter follows the chain, as it does on every other upload
        // path here: mipmapped only once the levels hold data. An alpha-tested
        // texture (SetAlphaCoverageCutoff, kept across Reload) gets its
        // coverage-preserving chain straight from the decoded pixels.
        glTextureParameteri(m_RendererID, GL_TEXTURE_MIN_FILTER, SelectMinFilter(false, false));

        bool uploadOk = true;
        for (GLenum error = glGetError(); error != GL_NO_ERROR; error = glGetError())
        {
            OLO_CORE_ERROR("OpenGLTexture2D::InvalidateImpl: upload failed with GL error {}", error);
            uploadOk = false;
        }
        if (!uploadOk)
        {
            m_IsLoaded = false;
            return false;
        }
        if (m_MipLevels > 1u && !PopulateMipChain(data))
        {
            // Level 0 uploaded cleanly and still samples with its non-mipped
            // filter; report failure without marking the texture unloaded.
            return false;
        }
        return true;
    }
    void OpenGLTexture2D::Bind(const u32 slot) const
    {
        OLO_PROFILE_FUNCTION();

        OpenGLSamplers::BindTextureUnit(slot, m_RendererID);

        // Update profiler counters
        RendererProfiler::GetInstance().IncrementCounter(RendererProfiler::MetricType::TextureBinds, 1);
    }

    bool OpenGLTexture2D::GetData(TArray64<u8>& outData, u32 mipLevel) const
    {
        OLO_PROFILE_FUNCTION();

        if (!m_IsLoaded || m_RendererID == 0)
        {
            OLO_CORE_ERROR("OpenGLTexture2D::GetData: Texture not loaded");
            return false;
        }

        if (m_Specification.Samples > 1u)
        {
            OLO_CORE_ERROR("OpenGLTexture2D::GetData: multisample texture readback is not supported");
            return false;
        }

        // Calculate mip dimensions
        u32 mipWidth = std::max(1u, m_Width >> mipLevel);
        u32 mipHeight = std::max(1u, m_Height >> mipLevel);

        // A BLOCK-COMPRESSED texture reads back its blocks and returns them decoded
        // to RGBA8 (#1533). A packed game's textures are cooked to BC7, and every CPU
        // reader of one -- a coat's colour map -- used to get nothing at all.
        if (IsCompressedFormat(m_Specification.Format))
        {
            GLint compressedSize = 0;
            glGetTextureLevelParameteriv(m_RendererID, static_cast<GLint>(mipLevel), GL_TEXTURE_COMPRESSED_IMAGE_SIZE,
                                         &compressedSize);
            if (compressedSize <= 0)
            {
                OLO_CORE_ERROR("OpenGLTexture2D::GetData: compressed level {} reports no image size", mipLevel);
                return false;
            }
            TArray64<u8> blocks;
            blocks.SetNum(static_cast<sizet>(compressedSize), EAllowShrinking::No);
            Utils::DrainGLErrors();
            glGetCompressedTextureImage(m_RendererID, static_cast<GLint>(mipLevel), compressedSize, blocks.GetData());
            if (GLenum error = glGetError(); error != GL_NO_ERROR)
            {
                OLO_CORE_ERROR("OpenGLTexture2D::GetData: GL error {} reading compressed level {}", error, mipLevel);
                return false;
            }
            if (!TextureCompression::DecodeReadbackToRGBA8(m_Specification.Format, mipWidth, mipHeight, std::move(blocks),
                                                           outData))
            {
                OLO_CORE_ERROR("OpenGLTexture2D::GetData: compressed level {} could not be decoded to RGBA8", mipLevel);
                return false;
            }
            return true;
        }

        // Determine bytes per pixel based on format
        u32 bytesPerPixel = 4;
        GLenum dataType = GL_UNSIGNED_BYTE;

        switch (m_Specification.Format)
        {
            case ImageFormat::R8:
            case ImageFormat::R8UI:
                bytesPerPixel = 1;
                dataType = GL_UNSIGNED_BYTE;
                break;
            case ImageFormat::R16UI:
                bytesPerPixel = 2;
                dataType = GL_UNSIGNED_SHORT;
                break;
            case ImageFormat::RG8:
                bytesPerPixel = 2;
                dataType = GL_UNSIGNED_BYTE;
                break;
            case ImageFormat::RG16UI:
                bytesPerPixel = 4;
                dataType = GL_UNSIGNED_SHORT;
                break;
            case ImageFormat::RG16F:
                bytesPerPixel = 8;
                dataType = GL_FLOAT;
                break;
            case ImageFormat::RGB8:
                bytesPerPixel = 3;
                dataType = GL_UNSIGNED_BYTE;
                break;
            case ImageFormat::RGBA8:
                bytesPerPixel = 4;
                dataType = GL_UNSIGNED_BYTE;
                break;
            case ImageFormat::R32F:
                bytesPerPixel = 4;
                dataType = GL_FLOAT;
                break;
            case ImageFormat::R32UI:
                // Same reasoning as R32I below, unsigned: the VSM page pool is
                // read back this way by its evidence tests.
                bytesPerPixel = 4;
                dataType = GL_UNSIGNED_INT;
                break;
            case ImageFormat::R32I:
                // Integer format — readback must use GL_INT, not the default
                // GL_UNSIGNED_BYTE, or the entity-ID values come back mangled.
                bytesPerPixel = 4;
                dataType = GL_INT;
                break;
            case ImageFormat::RG32F:
                bytesPerPixel = 8;
                dataType = GL_FLOAT;
                break;
            case ImageFormat::RGB32F:
                bytesPerPixel = 12;
                dataType = GL_FLOAT;
                break;
            case ImageFormat::RGBA32F:
                bytesPerPixel = 16;
                dataType = GL_FLOAT;
                break;
            case ImageFormat::RGBA16F:
                bytesPerPixel = 16;
                dataType = GL_FLOAT;
                break;
            default:
                OLO_CORE_ERROR("OpenGLTexture2D::GetData: Unsupported format for readback");
                return false;
        }

        sizet dataSize = static_cast<sizet>(mipWidth) * mipHeight * bytesPerPixel;
        outData.SetNum(dataSize, EAllowShrinking::No);

        // Drain leaked GL errors so the check below reflects only this readback
        // (see OpenGLTextureCubemap::GetFaceData for the spurious-failure this prevents).
        Utils::DrainGLErrors();

        // `dataSize` above is TIGHTLY packed, and GL's default pack alignment
        // is 4 — so without this an RGB8 row whose byte count is not a multiple
        // of 4 (any width not divisible by 4) fails GL_INVALID_OPERATION and
        // this returns false. See the header for the measurement.
        const Utils::GLPackAlignmentScope packAlignment;

        // Use DSA glGetTextureImage for readback
        glGetTextureImage(m_RendererID, static_cast<GLint>(mipLevel), m_DataFormat, dataType,
                          static_cast<GLsizei>(dataSize), outData.GetData());

        if (GLenum error = glGetError(); error != GL_NO_ERROR)
        {
            OLO_CORE_ERROR("OpenGLTexture2D::GetData: GL error {}", error);
            return false;
        }

        return true;
    }
} // namespace OloEngine
