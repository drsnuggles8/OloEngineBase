#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

// Offline block-texture compression (#440).
//
// This is the CPU / cook-time side of the texture-compression pipeline: it turns
// decoded 8-bit pixels into a GPU-ready BCn mip chain, (de)serializes that chain to
// a self-contained ".olotex" container, and offers a one-call file cook. The GL
// upload of the resulting blocks lives in the OpenGL backend
// (Platform/OpenGL/OpenGLTexture.cpp); this header intentionally has no GL / renderer
// dependency so it can be unit-tested without a graphics context.
//
// Encoders come from the vendored bc7enc_rdo library (BC7 via bc7enc, BC5 via rgbcx)
// and, for BC6H, the self-contained multi-mode encoder in BC6HEncoder.cpp; BC6H is
// decoded via the vendored bcdec header. They are pulled in only by
// TextureCompression.cpp so this header stays lightweight.

namespace OloEngine
{
    // BCn formats produced by the cook. Values are persisted in the .olotex container
    // header, so only ever append new entries — never renumber.
    enum class TextureCompressionFormat : u32
    {
        None = 0,
        BC7 = 1,        // RGBA, high quality, 16 bytes / 4x4 block. Base color / albedo / emissive.
        BC5 = 2,        // Two-channel (R,G), 16 bytes / 4x4 block. Tangent-space normal xy.
        BC6H = 3,       // RGB half-float HDR, 16 bytes / 4x4 block. Environment / IBL / emissive HDR.
                        // Unsigned variant (non-negative radiance); no alpha, never sRGB.
        BC6HSigned = 4, // As BC6H but the SIGNED variant (GL_COMPRESSED_RGB_BPTC_SIGNED_FLOAT),
                        // for HDR source data that carries negative components (#624).
        BC4 = 5,        // Single-channel (R), 8 bytes / 4x4 block — HALF the size of every
                        // other format here. Greyscale data: AO, roughness, height, masks.
                        // Samples as (R,R,R,1), see the note on EncodeBC4 (#624).
    };

    // True for the two BC6H variants, which share block geometry, the container layout
    // and the bcdec decode path and differ only in how endpoints are unquantized.
    [[nodiscard]] constexpr bool IsBC6H(TextureCompressionFormat format) noexcept
    {
        return format == TextureCompressionFormat::BC6H || format == TextureCompressionFormat::BC6HSigned;
    }

    enum class ImageFormat; // Renderer/Texture.h

    // A GPU-ready block-compressed image: a mip chain of raw BCn block bytes (mip 0 first).
    struct CompressedTextureImage
    {
        TextureCompressionFormat Format = TextureCompressionFormat::None;
        u32 Width = 0;         // base-level width in texels
        u32 Height = 0;        // base-level height in texels
        bool SRGB = false;     // source colour space; selects the sRGB GL internal format on upload
        bool HasAlpha = false; // true if the source carried a meaningful alpha channel (BC7 from
                               // 4-channel input); drives Texture::HasAlphaChannel() so an opaque
                               // BC7 albedo isn't mis-sorted into the transparent pass.
        // One entry per mip level (mip 0 = full resolution). Each holds the tightly
        // packed BCn blocks for that level: ceil(w/4) * ceil(h/4) * BlockSizeBytes.
        TArray<TArray64<u8>> Mips;
        // Runtime-only: the source .olotex path, set by the asset loader (NOT persisted
        // by SerializeToBlob). Lets the GPU texture report GetPath() so the asset-pack
        // serializer can re-read + embed the container. Empty for test/procedural images.
        FString SourcePath;

        [[nodiscard]] bool IsValid() const
        {
            return Format != TextureCompressionFormat::None && Width > 0 && Height > 0 && !Mips.IsEmpty();
        }

        [[nodiscard]] u32 MipLevels() const
        {
            return static_cast<u32>(Mips.Num());
        }
    };

    // Its members are plain values, a TArray of TArrays and an FString: none points into itself.
    template<>
    struct TIsTriviallyRelocatable<CompressedTextureImage>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<FString> && TIsTriviallyRelocatable_V<TArray<TArray64<u8>>>;
    };

    namespace TextureCompression
    {
        // Filename -> "is this a colour (sRGB) texture?" heuristic. Single source of
        // truth shared by the offline cook and the asset loader
        // (TextureSerializer::IsLikelyColorTextureByName delegates here) so the two can
        // never disagree on the same filename. Data-texture keywords (normal / metallic /
        // roughness / AO / height / ...) veto colour keywords (albedo / diffuse / base
        // color / emissive). Returns true for colour.
        [[nodiscard]] bool IsLikelyColorTexture(std::string_view filename);

        // ---- Block geometry ---------------------------------------------------
        // Bytes per 4x4 block: 8 for BC4, 16 for BC5/BC7/BC6H. 0 for None.
        [[nodiscard]] u32 BlockSizeBytes(TextureCompressionFormat format);
        // Number of 4x4 blocks spanning a mip dimension: ceil(dim / 4), at least 1.
        [[nodiscard]] u32 BlockCount(u32 dimension);
        // Byte size of one mip level's block data for the given texel dimensions.
        [[nodiscard]] sizet MipByteSize(TextureCompressionFormat format, u32 width, u32 height);

        // ---- Encode -----------------------------------------------------------
        // Source pixels are tightly packed, `channels` bytes/texel, row-major.
        // `generateMips` builds the full box-filtered chain; otherwise mip 0 only. An
        // sRGB BC7 chain is filtered in LINEAR light (#624 item 4) — averaging sRGB code
        // values directly darkens every mip; alpha is always averaged as stored, since it
        // is coverage rather than light.
        //
        // EncodeBC7 expands the source to RGBA (missing channels: G/B copy R for 1-ch,
        // A defaults to 255) before encoding all four channels.
        // EncodeBC5 encodes source channels 0 and 1 (R,G) — intended for normal xy.
        //
        // `preserveAlphaCoverage` marks the source as an alpha CUTOUT (#1453): with
        // `generateMips` and a 4-channel source, the chain is AlphaCoverageMips'
        // histogram-matched one, which keeps level 0's alpha-test coverage at every
        // cutoff, and it stops at AlphaCoverageMips::CappedLevelCount levels. The
        // caller decides; CompressImageFile measures it (AlphaCoverageMips::IsCutoutAlpha).
        [[nodiscard]] CompressedTextureImage EncodeBC7(const u8* pixels, u32 width, u32 height, u32 channels, bool srgb, bool generateMips,
                                                       bool preserveAlphaCoverage = false);
        // BC7 for an image made while the game runs: linear RGBA8, more than ten times faster
        // than EncodeBC7 and split over the workers. Within 1 dB of EncodeBC7 where the four channels of a
        // block rise and fall together, such as a colour stored times its cover. Not for a cook.
        [[nodiscard]] CompressedTextureImage EncodeBC7Quick(TArray64<u8> rgba, u32 width, u32 height, bool generateMips);
        [[nodiscard]] CompressedTextureImage EncodeBC5(const u8* pixels, u32 width, u32 height, u32 channels, bool generateMips);

        // Encode channel 0 (R) of the source to BC4 — 8 bytes per block, half of BC7.
        //
        // The decode is (R, R, R, 1) in this engine, on both the GPU (a texture swizzle
        // set at upload) and the CPU (DecodeToRGBA8). That is deliberate: it makes BC4
        // a drop-in for a greyscale source that would otherwise have been expanded to
        // R,R,R,255 and stored as BC7, so the auto-cook can pick it purely on measured
        // channel content without changing what any shader reads.
        [[nodiscard]] CompressedTextureImage EncodeBC4(const u8* pixels, u32 width, u32 height, u32 channels, bool generateMips);

        // Encode HDR RGB float source (channels >= 3, extra channels ignored; the R,G,B
        // triples are read row-major with `channels` floats/texel stride) to BC6H.
        //
        // `isSigned` selects GL_COMPRESSED_RGB_BPTC_SIGNED_FLOAT, which can represent
        // negative components; the unsigned variant
        // (GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT) is what environment maps / IBL / HDR
        // emissive want and clamps negatives to 0. Non-finite values are clamped to the
        // max representable half in both. Mips are box-filtered in linear space.
        //
        // The block encoder (BC6HEncoder.h) evaluates every BC6H mode and keeps the one
        // that decodes closest, so quality is per-block optimal across the mode set
        // rather than fixed to one mode.
        [[nodiscard]] CompressedTextureImage EncodeBC6H(const f32* pixels, u32 width, u32 height, u32 channels,
                                                        bool isSigned, bool generateMips);

        // ---- GPU encode hook (#624 item 3) ------------------------------------
        // Signature of a GPU BC6H level encoder: fills `outBlocks` with the tightly
        // packed blocks for one mip level, or returns false having logged why.
        using Bc6hGpuEncodeFn = bool (*)(const f32* rgb, u32 width, u32 height, bool isSigned,
                                         TArray64<u8>& outBlocks);

        // Hand EncodeBC6H a GPU encoder, or nullptr to take it away. Registered by
        // Renderer/BC6HGpuEncoder.h, which owns the compute pass; this header stays
        // free of any renderer or GL dependency, which is what lets the encoders be
        // unit-tested with no graphics context.
        //
        // When set, EncodeBC6H encodes each mip level on the GPU and falls back to the
        // CPU encoder for that level — loudly, one warning naming the level — if the
        // hook returns false. The fallback is a SPEED fallback, not a quality one:
        // both paths run the same mode search and emit the same container.
        void SetGpuBC6HEncoder(Bc6hGpuEncodeFn encoder);
        [[nodiscard]] bool HasGpuBC6HEncoder();

        // How many mip levels this process encoded on each path since start-up.
        // A cook that believes it used the GPU can check rather than assume, and a
        // silent fall back to the CPU shows up as a number instead of as a slow bake.
        struct Bc6hEncodeCounts
        {
            u64 GpuLevels = 0;
            u64 CpuLevels = 0;
        };
        [[nodiscard]] Bc6hEncodeCounts GetBC6HEncodeCounts();
        void ResetBC6HEncodeCounts();

        // True if any RGB component of the float source is negative — the signal that a
        // source needs the SIGNED BC6H variant. Reads `channels` floats/texel and looks
        // at the first three. Non-finite components are ignored (they are clamped by the
        // encoder either way, so they must not force the signed variant on their own).
        [[nodiscard]] bool HasNegativeComponents(const f32* pixels, u32 width, u32 height, u32 channels);

        // ---- Channel analysis (#624 item 5) -----------------------------------
        // What a decoded 8-bit image actually USES, measured rather than guessed from
        // its filename. This is the reliable half of "per-channel / packed-format
        // heuristics": every field below is a property of the pixels, so acting on it
        // cannot misfire the way a name-based rule can.
        struct ChannelUsage
        {
            bool HasAlpha = false;    // a 4-channel source whose alpha is NOT constant 255
            bool IsGreyscale = false; // R == G == B for every texel (or a 1-channel source)
            u32 VaryingChannels = 0;  // how many of R,G,B,A are not constant across the image
        };

        // `channels` is the source's own channel count as stb reports it: 1 = grey,
        // 2 = grey+alpha, 3 = RGB, 4 = RGBA.
        [[nodiscard]] ChannelUsage AnalyzeChannels(const u8* pixels, u32 width, u32 height, u32 channels);

        // ---- Decode (CPU) -----------------------------------------------------
        // Decompress one mip level to RGBA8 (4 bytes/texel). BC5 fills b=0, a=255;
        // BC4 fills g=b=r and a=255, matching the GPU swizzle.
        // Used by tests and the no-BPTC-hardware fallback upload path. Rejects BC6H
        // (an HDR format cannot be represented in 8-bit) — use DecodeToRGBAFloat for it.
        [[nodiscard]] bool DecodeToRGBA8(const CompressedTextureImage& image, u32 mipLevel,
                                         TArray64<u8>& outRGBA8, u32& outWidth, u32& outHeight);

        // Decompress one BC6H mip level (either variant) to RGBA float (4 floats/texel:
        // R,G,B and A=1), via the vendored bcdec reference decoder. Used by the BC6H
        // round-trip tests (an encoder-independent oracle) and by the no-BPTC-hardware
        // HDR fallback upload (which uploads the result as RGBA16F). Returns false for
        // non-BC6H formats.
        [[nodiscard]] bool DecodeToRGBAFloat(const CompressedTextureImage& image, u32 mipLevel,
                                             TArray64<f32>& outRGBA, u32& outWidth, u32& outHeight);

        // ---- GPU readback (CPU) ----------------------------------------------
        // The block format an engine ImageFormat holds; None for an uncompressed one.
        [[nodiscard]] TextureCompressionFormat FromImageFormat(ImageFormat format);
        // One mip's blocks, read back from a GPU texture, decoded to RGBA8: what
        // Texture2D::GetData returns for a block-compressed texture (#1533). False
        // for BC6H (HDR has no 8-bit form) and for blocks that do not fill the mip.
        [[nodiscard]] bool DecodeReadbackToRGBA8(ImageFormat format, u32 width, u32 height, TArray64<u8> blocks,
                                                 TArray64<u8>& outRGBA8);

        // ---- Container (.olotex) ---------------------------------------------
        [[nodiscard]] std::vector<u8> SerializeToBlob(const CompressedTextureImage& image);
        [[nodiscard]] bool DeserializeFromBlob(std::span<const u8> blob, CompressedTextureImage& out);
        [[nodiscard]] bool WriteFile(const std::string& path, const CompressedTextureImage& image);
        [[nodiscard]] bool ReadFile(const std::string& path, CompressedTextureImage& out);

        // ---- Offline cook -----------------------------------------------------
        struct CompressOptions
        {
            // None => auto-pick: an HDR source (.hdr / .exr, detected via stbi_is_hdr)
            // becomes BC6H — the SIGNED variant if the decoded pixels actually carry
            // negative components, which in practice needs a source format that can
            // represent them: stb's .hdr loader is RGBE and never produces a negative, so
            // for those the signed variant is reached by asking for it explicitly (here or
            // in the sidecar) — and otherwise color textures (albedo/emissive/...)
            // become sRGB BC7 with everything else defaulting to BC7. BC5 is NEVER
            // auto-chosen from the image alone: no property of the pixels distinguishes a
            // two-channel tangent-space normal from a roughness or AO map, so it is
            // reachable only by an explicit choice here or in the per-texture
            // ".oloimport" sidecar (Renderer/TextureImportSettings.h).
            TextureCompressionFormat Format = TextureCompressionFormat::None;
            bool SRGB = false;            // color-space hint for BC7 (ignored for BC5)
            bool AutoSRGBFromName = true; // when true, override SRGB using the filename heuristic
            bool GenerateMips = true;

            // When true (the default), a "<image>.oloimport" sidecar next to the source
            // is consulted. An explicit `Format` here beats the sidecar's, because None
            // is a real "unset" spelling; the sidecar's ColorSpace / GenerateMips beat
            // the values here, because `false` in this struct cannot be told apart from
            // a default. Set this false for a cook that must honour exactly what the
            // caller passed (the unit tests do).
            bool UseImportSettings = true;
        };

        // Load `srcImagePath` (any stb-supported image) and encode per `options`, returning
        // the in-memory BCn mip chain in `out` (no file written). This is the core of the
        // cook; the asset-pack builder uses it to auto-compress source textures and embed
        // the resulting container directly. Returns false on load/encode failure (logged).
        // Pixels are loaded with the same vertical flip the runtime texture loader uses.
        [[nodiscard]] bool CompressImageFile(const std::string& srcImagePath, const CompressOptions& options,
                                             CompressedTextureImage& out);

        // Load `srcImagePath` (any stb-supported image), encode per `options`, and write
        // the `.olotex` container to `dstOlotexPath`. Thin wrapper over CompressImageFile +
        // WriteFile. Returns false on load/encode/write failure (details logged).
        [[nodiscard]] bool CompressTextureFile(const std::string& srcImagePath, const std::string& dstOlotexPath,
                                               const CompressOptions& options);
    } // namespace TextureCompression
} // namespace OloEngine
