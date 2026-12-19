#pragma once
#include "OloEngine/Renderer/RHI/RHIResourceRegistry.h"
#include "OloEngine/Renderer/Texture.h"

#include <glad/gl.h>

namespace OloEngine
{

    class OpenGLTexture2D : public Texture2D
    {
      public:
        explicit OpenGLTexture2D(const TextureSpecification& specification);
        explicit OpenGLTexture2D(const std::string& path, bool srgb = false, const std::string& identityPath = "");
        OpenGLTexture2D(const DecodedImage& image, bool srgb, bool generateMips, std::string_view identityPath,
                        bool preserveAlphaCoverage);
        // Upload an offline block-compressed (BC7/BC5) mip chain (#440). Falls back to
        // CPU-decompressed RGBA8 when the driver lacks BPTC/RGTC support.
        explicit OpenGLTexture2D(const CompressedTextureImage& compressedImage);
        ~OpenGLTexture2D() override;

        const TextureSpecification& GetSpecification() const override
        {
            return m_Specification;
        }

        [[nodiscard("Store this!")]] u32 GetWidth() const override
        {
            return m_Width;
        }
        [[nodiscard("Store this!")]] u32 GetHeight() const override
        {
            return m_Height;
        }
        [[nodiscard("Store this!")]] u32 GetRendererID() const override
        {
            return m_RendererID;
        }

        [[nodiscard]] RHI::ResourceHandle GetRHIHandle() const override
        {
            return m_RHIHandle.Get();
        }
        [[nodiscard("Store this!")]] std::string_view GetPath() const override
        {
            return m_Path.ToView();
        }

        void SetData(void* data, u32 size) override;
        // Checked: false when the texture has no storage (its allocation failed at
        // creation) or the upload or mip generation raised a GL error.
        [[nodiscard]] bool TrySetData(void* data, u32 size) override;
        void SubImage(u32 x, u32 y, u32 width, u32 height, const void* data, u32 dataSize) override;
        bool RegenerateMips() override;
        void SetAlphaCoverageCutoff(f32 cutoff) override;
        [[nodiscard]] bool TryReplaceAlphaCoveragePixels(const void* data, u32 size, f32 cutoff) override;
        [[nodiscard("Store this!")]] f32 GetAlphaCoverageCutoff() const override
        {
            return m_AlphaCoverageCutoff;
        }
        void Invalidate(std::string_view path, u32 width, u32 height, const void* data, u32 channels) override;

        void Bind(u32 slot) const override;

        [[nodiscard("Store this!")]] bool IsLoaded() const override
        {
            return m_IsLoaded;
        }

        [[nodiscard("Use for transparency")]] bool HasAlphaChannel() const override
        {
            // For compressed textures the source's alpha presence is recorded at cook
            // time (m_CompressedHasAlpha) rather than inferred from the GL data format,
            // so an opaque BC7 albedo isn't mis-reported as alpha-bearing.
            if (IsCompressedFormat(m_Specification.Format))
                return m_CompressedHasAlpha;
            return m_DataFormat == GL_RGBA || m_Specification.Format == ImageFormat::RGBA8 ||
                   m_Specification.Format == ImageFormat::RGBA32F;
        }

        bool GetData(TArray64<u8>& outData, u32 mipLevel = 0) const override;

        [[nodiscard("Store this!")]] u32 GetMipLevelCount() const override
        {
            return m_MipLevels;
        }

        void Resize(u32 width, u32 height) override;
        bool Reload() override;

      private:
        [[nodiscard]] bool HasImmutableStorage() const;
        [[nodiscard]] bool SetDataImpl(void* data, u32 size);
        [[nodiscard]] bool InvalidateImpl(std::string_view path, u32 width, u32 height, const void* data, u32 channels);
        // CPU-decompress a block-compressed image and upload it as an uncompressed
        // RGBA8 texture (used when the driver lacks BPTC/RGTC support).
        void UploadDecompressedFallback(const CompressedTextureImage& image);
        void CreateStorage();
        // Fill levels 1..N from `level0` (tightly packed, RGBA8 when the cutoff is
        // active) and switch the min filter to the chain. With no alpha-coverage
        // cutoff this is glGenerateTextureMipmap; with one it is the CPU chain of
        // AlphaCoverageMips. `level0` may be null only for the GPU generator.
        // Returns false without enabling mip filtering if storage is missing or
        // mip generation / upload raises a GL error.
        [[nodiscard]] bool PopulateMipChain(const void* level0);
        [[nodiscard]] bool UsesAlphaCoverageChain() const;
        [[nodiscard]] static u32 CalculateFullMipCount(u32 width, u32 height);

      private:
        TextureSpecification m_Specification;

        FString m_Path;
        bool m_IsLoaded = false;
        u32 m_Width{};
        u32 m_Height{};
        u32 m_MipLevels = 1;
        // Whether levels 1..m_MipLevels-1 actually hold data. glTextureStorage2D
        // ALLOCATES the whole chain, so m_MipLevels > 1 only means the levels
        // exist — sampling one that was never written is defined but returns
        // undefined content. Resize() recreates storage without regenerating,
        // so selecting a mipmap min-filter on m_MipLevels alone would minify
        // against garbage. Only a real upload/generate flips this true.
        bool m_MipsPopulated = false;
        u32 m_RendererID{};
        // Generation-checked identity for m_RendererID above, kept in
        // lockstep by m_RHIHandle.Sync() at every site that assigns the
        // native name. RAII retires the entry, so a handle to a destroyed
        // object can never resolve to a recycled GL name (issue #691).
        RHI::ScopedResourceHandle m_RHIHandle;
        GLenum m_InternalFormat{};
        GLenum m_DataFormat{};
        // For block-compressed textures only: whether the source carried a meaningful
        // alpha channel (see HasAlphaChannel()). Ignored for uncompressed formats.
        bool m_CompressedHasAlpha = false;
        // Texture2D::SetAlphaCoverageCutoff; 0 = plain box chain. Survives Reload().
        f32 m_AlphaCoverageCutoff = 0.0f;

        // Double-buffered Pixel Buffer Objects for streaming uploads (see
        // TextureSpecification::Streaming). Created lazily on the first SetData and
        // alternated each call so the CPU copy never waits on the previous DMA.
        GLuint m_PBO[2]{};
        u32 m_PBOIndex = 0;
        u32 m_PBOCapacity = 0;
    };

} // namespace OloEngine
