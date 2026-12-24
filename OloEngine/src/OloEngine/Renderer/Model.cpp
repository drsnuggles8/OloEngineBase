// NOTE(OloEngine): Importing a model onto a scene entity (assigning MeshComponent and, for
// rigged/animated models, SkeletonComponent + AnimationStateComponent + MaterialComponent) is
// handled by OloEngine::ModelImporter (Scene/ModelImporter.h), the single source of truth shared
// by the editor import buttons, viewport drag-drop, and scene deserialization.
#include "OloEnginePCH.h"
#include "OloEngine/Core/DebugLevers.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "OloEngine/Renderer/AssimpTriangleIndices.h"
#include "OloEngine/Renderer/EmbeddedModelTexture.h"
#include "OloEngine/Renderer/GltfPhysicalMaterial.h"
#include "OloEngine/Renderer/Model.h"
#include "OloEngine/Renderer/ModelTexturePath.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/MeshOptimization.h"
#include "OloEngine/Renderer/SubmeshMaterialResolve.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualMesh.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualMeshBuilder.h"
#include "OloEngine/Asset/MeshCache.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Serialization/ImportedMaterialCodec.h"
#include "OloEngine/Task/ParallelFor.h"

#include "OloEngine/Renderer/AssimpSmoothNormals.h"
#include "OloEngine/Renderer/PercentDecodingAssimpIO.h"

#include <assimp/GltfMaterial.h>
#include <assimp/config.h> // AI_CONFIG_PP_GSN_MAX_SMOOTHING_ANGLE (issue #653)
#include <stb_image/stb_image.h>
#include <stb_image/stb_image_write.h>

#include <iomanip>
#include <optional>
#include <sstream>

namespace OloEngine
{
    namespace
    {
        std::string ToLowerCopy(std::string value)
        {
            std::ranges::transform(value, value.begin(),
                                   [](unsigned char c)
                                   { return static_cast<char>(std::tolower(c)); });
            return value;
        }

        bool IsModelImportDiagnosticsEnabled()
        {
            return Levers::ModelImportDiagnostics();
        }

        bool IsObjModelPath(const std::filesystem::path& path)
        {
            return ToLowerCopy(path.extension().string()) == ".obj";
        }

        std::string GetStaticMeshCachePrefix(bool effectiveFlipUV)
        {
            // Vertex UVs are baked into the .omesh cache. Keep the flipped-UV
            // variant separate from older/default caches so reload/reimport
            // cannot silently reuse geometry imported with different UVs.
            return effectiveFlipUV ? "static_uvflip_v1" : std::string{};
        }

        // The ONE post-process step set for the static route. The cold import and the
        // warm-cache material rebuild both use it: the rebuild walks the processed tree in
        // DFS order and relies on visiting the same meshes, in the same order, as the cold
        // import that wrote the cache (#629). Two copies of this list drifted before.
        //
        // Deliberately omitted:
        //   aiProcess_FindDegenerates — with its default configuration it does not remove a
        //     triangle whose corners share a position; it turns it into a LINE or POINT
        //     face inside the same triangle mesh. ProcessMesh read every face as three
        //     indices, so one such face shifted the rest of the index stream and the mesh
        //     came out as garbage (issue #1440: a UV sphere's pole triangles). Zero-area
        //     triangles are harmless to draw, the AnimatedModel route has always kept them,
        //     and MeshOptimization::OptimizeMesh reports them — so they are kept here too.
        //   aiProcess_OptimizeMeshes — would merge meshes that share materials
        //     across nodes. We run meshoptimizer ourselves (MeshOptimization::
        //     OptimizeMesh in MeshSource::Build) on a per-Assimp-mesh basis,
        //     and material slots stay aligned 1:1 with submeshes. Letting
        //     Assimp pre-merge changes that mapping.
        //   aiProcess_FlipWindingOrder — OpenGL front-face is CCW and our
        //     incoming data is already CCW. Flipping here would invert
        //     backface culling for every imported asset.
        //   aiProcess_GlobalScale — requires AI_CONFIG_GLOBAL_SCALE_FACTOR_KEY
        //     to be set; scenes carry their own scale via TransformComponent.
        constexpr u32 kStaticImportFlags =
            aiProcess_Triangulate |           // Make sure we get triangles
            aiProcess_GenSmoothNormals |      // Shared smooth normals when missing (#653)
            aiProcess_CalcTangentSpace |      // Calculate tangents and bitangents
            aiProcess_JoinIdenticalVertices | // Deduplicate identical vertices for smaller buffers
            aiProcess_ValidateDataStructure | // Validate the imported data structure
            aiProcess_FindInvalidData |       // Drop NaN/Inf normals, duplicate UVs, etc.
            aiProcess_SortByPType |           // Split by primitive type; drops lines/points (see below)
            aiProcess_PreTransformVertices;   // Bake node transforms into vertices (safe for static meshes)

        // The importer properties that go with kStaticImportFlags. Same reason for sharing.
        void ConfigureStaticImporter(Assimp::Importer& importer)
        {
            // A glTF's external files are named by percent-encoded URIs (#1259).
            importer.SetIOHandler(new PercentDecodingAssimpIO());
            // GenSmoothNormals, not GenNormals, for meshes that arrive WITHOUT normals: flat per-face
            // normals split every shared vertex, so JoinIdenticalVertices cannot re-weld them and the
            // mesh reaches meshoptimizer as a disconnected triangle soup — no usable LOD (classic OR
            // virtual), faceted shading, and a bloated vertex buffer (issue #653). Smooth normals are
            // shared, so the mesh welds. The smoothing angle keeps genuine hard creases (> ~66 deg)
            // split, which is the correct result for hard-surface geometry. A no-op when the source
            // already carries normals. Every read goes through AssimpSmoothNormals.h, which
            // generates them correctly on indexed meshes.
            importer.SetPropertyFloat(AI_CONFIG_PP_GSN_MAX_SMOOTHING_ANGLE, 66.0f);
            // Keep each authored node mesh reference as a separate baked instance.
            // The default PTV behaviour merges all meshes with the same material,
            // losing submesh identity and the per-instance submission count.
            importer.SetPropertyBool(AI_CONFIG_PP_PTV_KEEP_HIERARCHY, true);
            // A static mesh draws triangles only. SortByPType moves line and point
            // primitives (a glTF LINES/POINTS primitive, an OBJ 'l' element) into meshes of
            // their own and this removes those meshes, so no two-index face ever reaches
            // ProcessMesh (issue #1440). LoadModel says so when the source had any.
            importer.SetPropertyInteger(AI_CONFIG_PP_SBP_REMOVE, aiPrimitiveType_POINT | aiPrimitiveType_LINE);
        }

        // Scan directory for a file whose stem matches (case-insensitive) with any common image extension.
        // Returns empty path if nothing found.
        std::filesystem::path FindTextureInDirectory(const std::filesystem::path& directory, const std::filesystem::path& filenameHint)
        {
            static constexpr std::array<std::string_view, 7> kImageExtensions = {
                ".png", ".jpg", ".jpeg", ".tga", ".bmp", ".hdr", ".dds"
            };

            std::string targetStem = ToLowerCopy(filenameHint.stem().string());

            std::error_code ec;
            for (const auto& entry : std::filesystem::directory_iterator(directory, ec))
            {
                if (!entry.is_regular_file())
                {
                    continue;
                }

                const auto& entryPath = entry.path();
                if (std::string entryStem = ToLowerCopy(entryPath.stem().string()); entryStem != targetStem)
                {
                    continue;
                }

                // Stem matches — check if the extension is a known image format
                std::string ext = ToLowerCopy(entryPath.extension().string());

                if (std::ranges::find(kImageExtensions, ext) != kImageExtensions.end())
                {
                    return entryPath;
                }
            }

            return {};
        }

        // Try to discover a PBR companion texture by replacing an albedo-like suffix
        // with the given PBR suffix. E.g., "cerberus_A.png" + "_N" → "cerberus_N.png".
        // Uses FindTextureInDirectory for case-insensitive matching.
        std::filesystem::path DiscoverPBRCompanion(
            const std::filesystem::path& directory,
            const std::filesystem::path& albedoPath,
            std::string_view pbrSuffix)
        {
            static constexpr std::array<std::string_view, 5> kAlbedoSuffixes = {
                "_A", "_a", "_albedo", "_Albedo", "_diffuse"
            };

            std::string stem = albedoPath.stem().string();

            for (auto alSuffix : kAlbedoSuffixes)
            {
                if (stem.size() > alSuffix.size() && stem.ends_with(alSuffix))
                {
                    std::string baseName = stem.substr(0, stem.size() - alSuffix.size());
                    std::string candidateStem = baseName + std::string(pbrSuffix);
                    // Use any extension — FindTextureInDirectory checks all image extensions
                    std::filesystem::path hint = candidateStem + ".png";
                    auto result = FindTextureInDirectory(directory, hint);
                    if (!result.empty())
                    {
                        return result;
                    }
                }
            }

            return {};
        }

        std::filesystem::path FindFirstTextureByStem(
            const std::filesystem::path& directory,
            std::initializer_list<std::string_view> stems)
        {
            for (std::string_view stem : stems)
            {
                auto result = FindTextureInDirectory(directory, std::filesystem::path(std::string(stem) + ".png"));
                if (!result.empty())
                    return result;
            }

            return {};
        }

        u8 FloatFactorToByte(f32 value)
        {
            if (!std::isfinite(value))
                value = 0.0f;

            value = std::clamp(value, 0.0f, 1.0f);
            return static_cast<u8>(std::lround(value * 255.0f));
        }

        u8 ScaleByteByFactor(u8 value, f32 factor)
        {
            if (!std::isfinite(factor))
                factor = 1.0f;

            const auto normalized = static_cast<f32>(value) / 255.0f;
            return FloatFactorToByte(normalized * factor);
        }

        struct StbiImageDeleter
        {
            void operator()(stbi_uc* data) const noexcept
            {
                ::stbi_image_free(data);
            }
        };

        struct SingleChannelImage
        {
            i32 Width = 0;
            i32 Height = 0;
            std::unique_ptr<stbi_uc, StbiImageDeleter> Pixels;

            [[nodiscard]] bool IsValid() const noexcept
            {
                return Pixels && Width > 0 && Height > 0;
            }
        };

        SingleChannelImage LoadSingleChannelImage(const std::filesystem::path& path)
        {
            if (path.empty())
                return {};

            i32 width = 0;
            i32 height = 0;
            i32 channels = 0;

            // TOP-DOWN (file row order), deliberately NOT flipped for OpenGL.
            //
            // This used to flip, to match Texture2D::Create(path), because the packed
            // result was uploaded straight to the GPU and so had to arrive already in
            // OpenGL's bottom-left origin. The packed result is now written out as a .png
            // first and loaded back through Texture2D::Create(path), which applies that
            // flip itself — flipping here as well would invert the metallic-roughness map
            // relative to every other map on the material. One flip, at load, same as any
            // image file: that is what DecodedBitmap's TOP-DOWN contract buys.
            stbi_uc* pixels = ::stbi_load(path.string().c_str(), &width, &height, &channels, 1);
            if (!pixels)
            {
                OLO_CORE_WARN("Model: Failed to load single-channel material texture '{}'", path.string());
                return {};
            }

            SingleChannelImage image;
            image.Width = width;
            image.Height = height;
            image.Pixels.reset(pixels);
            return image;
        }

        u8 SampleSingleChannelNearest(const SingleChannelImage& image, u32 x, u32 y, u32 width, u32 height, u8 fallback)
        {
            if (!image.IsValid() || width == 0 || height == 0)
                return fallback;

            const auto sourceX = std::min(static_cast<u32>(image.Width - 1), (x * static_cast<u32>(image.Width)) / width);
            const auto sourceY = std::min(static_cast<u32>(image.Height - 1), (y * static_cast<u32>(image.Height)) / height);
            return image.Pixels.get()[static_cast<sizet>(sourceY) * static_cast<sizet>(image.Width) + sourceX];
        }

        // A bitmap in RGBA8, TOP-DOWN (image-file) row order — i.e. exactly the
        // orientation a .png on disk stores. Every consumer starts from this: a cook
        // writes it straight out as a PNG, and an in-memory upload flips it into
        // OpenGL's bottom-left origin (which is what the on-disk loader does too, via
        // stbi's flip-on-load). Produced both by decoding an embedded texture and by
        // packing two single-channel maps into one.
        struct DecodedBitmap
        {
            TArray64<u8> RGBA;
            u32 Width = 0;
            u32 Height = 0;
        };

        // The legacy/specular workflow ships metallic and roughness as two separate
        // single-channel files; the PBR shader wants them packed into one texture. The
        // packed result exists only in memory, which used to mean it had no path and no
        // asset handle — so ImportedMaterialCodec recorded an empty reference and the
        // .omesh silently came back without a metallic-roughness map, the same defect
        // issue #791 fixed for embedded textures. It is now cooked to a real file too,
        // so this returns PIXELS and the caller cooks them.
        std::optional<DecodedBitmap> BuildPackedMetallicRoughnessPixels(
            const std::filesystem::path& metallicPath,
            const std::filesystem::path& roughnessPath,
            f32 metallicFallback,
            f32 roughnessFallback,
            f32 metallicScale,
            f32 roughnessScale)
        {
            auto metallicImage = LoadSingleChannelImage(metallicPath);
            auto roughnessImage = LoadSingleChannelImage(roughnessPath);
            if (!metallicImage.IsValid() && !roughnessImage.IsValid())
                return std::nullopt;

            const auto width = static_cast<u32>(metallicImage.IsValid() ? metallicImage.Width : roughnessImage.Width);
            const auto height = static_cast<u32>(metallicImage.IsValid() ? metallicImage.Height : roughnessImage.Height);
            if (width == 0 || height == 0)
                return std::nullopt;

            const auto pixelCount = static_cast<sizet>(width) * static_cast<sizet>(height);
            if (pixelCount > (std::numeric_limits<u32>::max() / 4u))
            {
                OLO_CORE_WARN("Model: Refusing to pack oversized metallic-roughness texture ({}x{})", width, height);
                return std::nullopt;
            }

            TArray64<u8> packed(pixelCount * 4u);
            const auto metallicFallbackByte = FloatFactorToByte(metallicFallback);
            const auto roughnessFallbackByte = FloatFactorToByte(roughnessFallback);

            for (u32 y = 0; y < height; ++y)
            {
                for (u32 x = 0; x < width; ++x)
                {
                    const auto metallicSample = SampleSingleChannelNearest(metallicImage, x, y, width, height, metallicFallbackByte);
                    const auto roughnessSample = SampleSingleChannelNearest(roughnessImage, x, y, width, height, roughnessFallbackByte);
                    const auto offset = (static_cast<sizet>(y) * width + x) * 4u;

                    // glTF/PBR convention used by PBRCommon.glsl: G = roughness, B = metallic.
                    packed[offset + 0] = 0;
                    packed[offset + 1] = roughnessImage.IsValid() ? ScaleByteByFactor(roughnessSample, roughnessScale) : roughnessSample;
                    packed[offset + 2] = metallicImage.IsValid() ? ScaleByteByFactor(metallicSample, metallicScale) : metallicSample;
                    packed[offset + 3] = 255;
                }
            }

            // TOP-DOWN, matching DecodedBitmap's contract: LoadSingleChannelImage reads
            // rows in file order and this loop preserves them, so the cook can write these
            // bytes straight out as a .png and Texture2D::Create(path) flips them on load
            // exactly as it would for any other image file.
            return DecodedBitmap{ std::move(packed), width, height };
        }

        // Sanity cap on embedded textures. A hostile (or just thoughtlessly
        // exported) glTF can declare arbitrary dimensions; without a limit we
        // would happily ask stb_image to decode several gigabytes of RGBA on
        // a single drag-and-drop. 100M pixels = 400MB at RGBA8 — generous
        // enough for any plausible game texture, small enough that a single
        // allocation cannot exhaust 32-bit address space.
        constexpr u64 kMaxEmbeddedTexturePixels = 100'000'000ULL;
        static_assert(kMaxEmbeddedTexturePixels * 4ULL <= std::numeric_limits<u32>::max(),
                      "Embedded-texture pixel cap must keep the RGBA byte count within u32 — "
                      "Texture2D::SetData takes the size as u32.");

        // Decode an Assimp embedded texture. glTF / FBX may embed the bitmap either
        // as compressed bytes (PNG/JPG in pcData, mHeight==0, mWidth=byte-length —
        // this covers both a GLB binary chunk and a base64 data URI, which Assimp has
        // already decoded) or as raw BGRA aiTexel pixels (mWidth/mHeight = dimensions).
        std::optional<DecodedBitmap> DecodeEmbeddedTopDown(const aiTexture* embedded)
        {
            if (!embedded || !embedded->pcData)
                return std::nullopt;

            DecodedBitmap out;

            if (embedded->mHeight == 0)
            {
                // Compressed: pcData is a raw byte buffer of size mWidth.
                if (embedded->mWidth == 0)
                    return std::nullopt;

                i32 w = 0;
                i32 h = 0;
                i32 channels = 0;
                // No flip: this helper's contract is TOP-DOWN. The GPU path flips below.
                ::stbi_set_flip_vertically_on_load_thread(0);
                stbi_uc* decoded = ::stbi_load_from_memory(
                    reinterpret_cast<const stbi_uc*>(embedded->pcData),
                    static_cast<i32>(embedded->mWidth),
                    &w, &h, &channels, STBI_rgb_alpha);

                if (!decoded || w <= 0 || h <= 0)
                {
                    if (decoded)
                        ::stbi_image_free(decoded);
                    return std::nullopt;
                }

                if (static_cast<u64>(w) * static_cast<u64>(h) > kMaxEmbeddedTexturePixels)
                {
                    OLO_CORE_WARN("Model: Refusing oversized embedded texture {}x{} (cap {} pixels)",
                                  w, h, kMaxEmbeddedTexturePixels);
                    ::stbi_image_free(decoded);
                    return std::nullopt;
                }

                out.Width = static_cast<u32>(w);
                out.Height = static_cast<u32>(h);
                out.RGBA.Append(decoded, static_cast<i64>(out.Width) * out.Height * 4u);
                ::stbi_image_free(decoded);
            }
            else
            {
                // Raw aiTexel data is BGRA8 in row-major top-to-bottom order.
                out.Width = embedded->mWidth;
                out.Height = embedded->mHeight;
                if (out.Width == 0 || out.Height == 0)
                    return std::nullopt;

                if (static_cast<u64>(out.Width) * static_cast<u64>(out.Height) > kMaxEmbeddedTexturePixels)
                {
                    OLO_CORE_WARN("Model: Refusing oversized embedded texture {}x{} (cap {} pixels)",
                                  out.Width, out.Height, kMaxEmbeddedTexturePixels);
                    return std::nullopt;
                }

                out.RGBA.SetNum(static_cast<sizet>(out.Width) * out.Height * 4u, EAllowShrinking::No);
                for (sizet i = 0; i < static_cast<sizet>(out.Width) * out.Height; ++i)
                {
                    const aiTexel& src = embedded->pcData[i];
                    out.RGBA[i * 4u + 0] = src.r;
                    out.RGBA[i * 4u + 1] = src.g;
                    out.RGBA[i * 4u + 2] = src.b;
                    out.RGBA[i * 4u + 3] = src.a;
                }
            }

            return out;
        }

        // Reverse the row order of a tightly-packed RGBA8 image in place.
        void FlipRowsInPlace(TArray64<u8>& rgba, u32 width, u32 height)
        {
            const sizet stride = static_cast<sizet>(width) * 4u;
            for (u32 y = 0; y < height / 2u; ++y)
            {
                const sizet top = static_cast<sizet>(y) * stride;
                const sizet bottom = static_cast<sizet>(height - 1u - y) * stride;
                std::swap_ranges(rgba.begin() + static_cast<std::ptrdiff_t>(top),
                                 rgba.begin() + static_cast<std::ptrdiff_t>(top + stride),
                                 rgba.begin() + static_cast<std::ptrdiff_t>(bottom));
            }
        }

        // Build a GPU-only Texture2D from an embedded bitmap. The on-disk loader flips
        // rows for OpenGL's bottom-left origin, so we flip embedded data the same way
        // to keep UVs consistent between embedded and external assets.
        // srgb mirrors Texture2D::Create(path, srgb) — pass true for albedo /
        // base-color / emissive so the GPU converts samples to linear.
        //
        // This is the FALLBACK now: CookEmbeddedTexture (below) writes an embedded
        // bitmap out as a real .png under the asset cache, so that it gains a path —
        // and, when a project is mounted, an AssetHandle too — and therefore survives
        // the .omesh cache and the asset pack. Since issue #791 the cook no longer
        // requires a project, so this path only runs when the cook genuinely FAILS (no
        // writable cache directory, an undecodable bitmap). The mesh then renders
        // correctly for this session but the texture cannot persist — which is why the
        // cache-write site refuses to store a material table containing one.
        Ref<Texture2D> CreateTextureFromEmbedded(const aiTexture* embedded, bool srgb = false)
        {
            auto decoded = DecodeEmbeddedTopDown(embedded);
            if (!decoded)
                return nullptr;

            FlipRowsInPlace(decoded->RGBA, decoded->Width, decoded->Height);

            TextureSpecification spec;
            spec.Width = decoded->Width;
            spec.Height = decoded->Height;
            spec.Format = ImageFormat::RGBA8;
            spec.GenerateMips = true;
            spec.MipLevels = 0;
            spec.SRGB = srgb;

            auto texture = Texture2D::Create(spec);
            if (!texture || !texture->IsLoaded())
                return nullptr;

            texture->SetData(decoded->RGBA.GetData(), static_cast<u32>(decoded->RGBA.Num()));
            return texture;
        }

        // FNV-1a 64, as used by MeshCache to content-address a .omesh by source path.
        u64 HashString(std::string_view s)
        {
            u64 hash = 14695981039346656037ULL;
            for (const char c : s)
            {
                hash ^= static_cast<u64>(static_cast<unsigned char>(c));
                hash *= 1099511628211ULL;
            }
            return hash;
        }

        // ────────────────────────────────────────────────────────────────────────
        // Cooking an EMBEDDED texture into a real Texture asset (issue #629 follow-up)
        //
        // A texture embedded in a glTF/GLB/FBX (base64 data URI or binary chunk) has no
        // file on disk and no AssetHandle — Model used to decode it straight to a GPU
        // texture and nothing else. ImportedMaterialCodec references textures by handle
        // (with a source-path fallback), so an embedded texture survived NEITHER the
        // .omesh dev cache NOR the asset pack: reopen the editor and the material came
        // back with its factors but no maps, and a shipped build lost the textures of
        // every model that embeds them — which is most GLB files.
        //
        // The fix is upstream of the codec, not inside it: give the texture a real
        // identity at import time. We decode it once, write it into the asset cache as a
        // plain .png, and (when there is an editor asset manager) ImportAsset it, after
        // which it is an ordinary Texture2D asset — a path, a registry handle, an
        // asset-pack entry — and BOTH containers already work with zero codec changes.
        //
        // NO PROJECT REQUIRED (issue #791). The cook originally bailed out unless a
        // project with an EditorAssetManager was mounted, which quietly reintroduced the
        // very bug it was written to fix for every project-less load: the texture stayed
        // an in-memory decode with no path and no handle, and the .omesh written right
        // after recorded an EMPTY reference for the slot. Cold load: textured. Warm load:
        // no albedo map, no error. The two halves are now separated — the cache
        // DIRECTORY comes from MeshCache (which falls back to a CWD-relative "assets"
        // exactly as the .omesh itself does), and asset REGISTRATION is best-effort on
        // top. A path alone is enough for the .omesh, because ImportedMaterialCodec's
        // RealizeTexture resolves the recorded path before it ever consults the handle.
        //
        // STABILITY (the property that matters): the cooked filename is derived from
        // FNV-1a-64(canonical model path + '|' + the Assimp texture reference) plus the
        // colour-space intent — no counters, no timestamps, no randomness. Re-importing
        // the same model yields the same filename, and ImportAsset returns the EXISTING
        // registry handle for a path it has already seen. So the handle is stable across
        // re-imports, the pack does not churn between builds, and a scene reference to
        // the texture does not rot. An existing cooked file is left alone (not rewritten)
        // so its timestamp — and therefore the asset registry's LastWriteTime — is stable
        // too.
        //
        // COLOUR SPACE IN THE NAME: both the packed-runtime loader
        // (TextureSerializer::TryLoadData) and the asset-pack cook decide sRGB from the
        // FILENAME (TextureCompression::IsLikelyColorTexture), so the intent is baked
        // into the cooked name: "_basecolor" for sRGB (a colour keyword) and "_linear"
        // for linear data (no keyword => the heuristic's conservative linear default).
        // Get this wrong and an albedo map ships without its gamma conversion.
        //
        // NOTE the path-traversal guard in LoadMaterialTextures is untouched by this:
        // the cooked path is constructed by the engine from a hash, never from a string
        // in the model file, so no attacker-controlled component reaches the filesystem.
        // ────────────────────────────────────────────────────────────────────────
        // An RGBA8 bitmap the importer synthesised rather than read off disk, ready to be
        // written out. `Produce` is only invoked when the cooked file is not already there,
        // so a warm cook never pays for the decode/pack it would throw away.
        using RgbaProducer = std::function<std::optional<DecodedBitmap>()>;

        // Writes a synthesised bitmap into the asset cache under a name derived from
        // `identity`, registers it as an asset where that is possible, and hands back the
        // path. Shared by every texture the importer builds in memory — see the two callers
        // below — because they all face the same problem: a Texture2D with no file behind it
        // has no identity, and ImportedMaterialCodec can only persist an identity.
        std::optional<std::filesystem::path> CookRgbaToAssetCache(std::string_view namePrefix,
                                                                  const std::string& identity,
                                                                  bool srgb,
                                                                  const RgbaProducer& produce)
        {
            // The cook does NOT require a project (issue #791). It used to bail out when
            // there was no active project or no EditorAssetManager, which left the texture
            // as a GPU-only decode with neither a path nor a handle — and the .omesh written
            // moments later therefore recorded an EMPTY texture reference for that slot. The
            // cold load looked right, the warm load came back with no map at all, and nothing
            // said so. A registry handle is a bonus (it is what puts the texture in the asset
            // pack); the PATH is what the .omesh actually needs, and a path can be produced
            // with no project at all.
            //
            // MeshCache owns the asset-root fallback (project asset dir, else CWD-relative
            // "assets") so the cooked texture lands under the SAME root as the .omesh that
            // will reference it — see GetEmbeddedTextureCacheDirectory.
            std::error_code ec;
            const std::filesystem::path cacheDir = MeshCache::GetEmbeddedTextureCacheDirectory();
            if (!std::filesystem::is_directory(cacheDir, ec))
            {
                OLO_CORE_WARN("Model: Texture cache dir '{}' is unavailable — the texture cannot be persisted",
                              cacheDir.string());
                return std::nullopt;
            }

            // Stable, deterministic identity — see STABILITY above.
            std::ostringstream name;
            name << namePrefix << std::hex << std::setw(16) << std::setfill('0') << HashString(identity)
                 << (srgb ? "_basecolor" : "_linear") << ".png";
            const std::filesystem::path cookedPath = cacheDir / name.str();

            if (!std::filesystem::exists(cookedPath, ec))
            {
                auto decoded = produce();
                if (!decoded)
                    return std::nullopt;

                // WRITE TO A TEMPORARY, THEN RENAME. The existence check above is the only
                // thing standing between a warm load and a re-cook, so a half-written file is
                // permanent: it exists, so nothing ever rewrites it, and every later load hands
                // the material a truncated or empty texture. Writing in place makes that the
                // outcome of any crash mid-write — and of two processes cooking the same
                // texture at once, which is routine here, because ctest runs each case in its
                // own process against one shared repo-relative cache directory.
                //
                // A rename within a directory is atomic, so a reader sees either no file or the
                // whole file. The temp name carries a random token so two processes cooking the
                // same texture never collide on the temporary itself (there is no portable
                // process-id accessor in the engine's HAL, and uniqueness only has to hold
                // among concurrent cooks in one directory).
                std::random_device rd;
                const u64 token = (static_cast<u64>(rd()) << 32) ^ rd();
                std::ostringstream tempName;
                tempName << cookedPath.stem().string() << ".tmp"
                         << std::hex << std::setw(16) << std::setfill('0') << token << ".png";
                const std::filesystem::path tempPath = cookedPath.parent_path() / tempName.str();

                // Written TOP-DOWN, like any image file: Texture2D::Create(path) flips it
                // on load, so a cooked bitmap and the same bitmap shipped loose end up with
                // identical orientation on the GPU.
                const int written = ::stbi_write_png(
                    tempPath.string().c_str(),
                    static_cast<int>(decoded->Width), static_cast<int>(decoded->Height), 4,
                    decoded->RGBA.GetData(), static_cast<int>(decoded->Width * 4u));
                if (written == 0)
                {
                    OLO_CORE_WARN("Model: Failed to write cooked texture '{}'", tempPath.string());
                    std::filesystem::remove(tempPath, ec);
                    return std::nullopt;
                }

                std::error_code renameEc;
                std::filesystem::rename(tempPath, cookedPath, renameEc);
                if (renameEc)
                {
                    // A racing process that finished first is the expected loser-path here, and
                    // its file is equally valid (same identity => same pixels), so treat an
                    // existing destination as success rather than failing the cook.
                    std::filesystem::remove(tempPath, ec);
                    if (std::error_code existsEc; !std::filesystem::exists(cookedPath, existsEc))
                    {
                        OLO_CORE_WARN("Model: Failed to publish cooked texture '{}': {}",
                                      cookedPath.string(), renameEc.message());
                        return std::nullopt;
                    }
                }
                OLO_CORE_TRACE("Model: Cooked texture '{}' -> {}", identity, cookedPath.string());
            }

            // Registering the file (or fetching the handle it already has) gives the texture its
            // asset handle in this session. The file is under cache/, so that handle is derived
            // from its path and the entry is never written to the tracked AssetRegistry.oar
            // (#1664); the pack cook registers it again from disk under the same handle. That
            // needs an EditorAssetManager, which only exists in an editor session with a project
            // mounted — so it is best-effort, NOT a precondition. Failing it costs the packed
            // runtime its handle; returning nullopt here would additionally cost the .omesh
            // its path, which is the strictly worse outcome the cook exists to prevent.
            Ref<AssetManagerBase> managerBase = Project::GetActive() ? Project::GetAssetManager() : nullptr;
            if (auto* editor = dynamic_cast<EditorAssetManager*>(managerBase.Raw()))
            {
                if (static_cast<u64>(editor->ImportAsset(cookedPath)) == 0)
                {
                    OLO_CORE_WARN("Model: Could not register cooked texture '{}' as an asset — it will round-trip "
                                  "the .omesh cache by path but will be missing from the asset pack",
                                  cookedPath.string());
                }
            }

            return cookedPath;
        }

        std::optional<std::filesystem::path> CookEmbeddedTexture(const aiTexture* embedded,
                                                                 const std::string& modelSourcePath,
                                                                 const std::string& assimpTextureRef,
                                                                 bool srgb)
        {
            std::error_code ec;
            const std::filesystem::path canonicalModel = std::filesystem::weakly_canonical(modelSourcePath, ec);
            const std::string modelKey = ec ? modelSourcePath : canonicalModel.generic_string();

            return CookRgbaToAssetCache("emb_", modelKey + "|" + assimpTextureRef, srgb,
                                        [embedded]
                                        { return DecodeEmbeddedTopDown(embedded); });
        }

        // The packed metallic-roughness map, cooked to a real file for the same reason an
        // embedded texture is: it is synthesised in memory, so without a file it has no
        // identity and cannot survive the .omesh. Always LINEAR — it is data, not colour —
        // so the cooked name carries the "_linear" intent and the pack/runtime loaders read
        // it back as linear too.
        //
        // The identity is the same tuple that keys the in-session cache: both source paths
        // plus both scalar factors. Change any one and the packed pixels change, so a
        // different file must be cooked; change none and the existing file is reused, which
        // keeps its timestamp — and the asset registry's LastWriteTime — stable.
        // THE identity of a packed metallic-roughness map — every input that changes a pixel of
        // it, and nothing else. Used for BOTH the cooked filename and the in-session
        // `m_LoadedTextures` key, deliberately: those two are the same question ("is this the
        // same texture?") and answering it two ways lets them disagree. They did — the
        // in-session key omitted the two scales, so two materials that differ only in whether
        // a metallic/roughness FACTOR was declared (same paths, same values) shared one cache
        // entry while cooking to two different files, and the second material silently got the
        // first one's texture.
        //
        // Paths are weakly-canonicalised, matching MeshCache::HashSourcePath and
        // CookEmbeddedTexture: the same file reached by a different spelling (relative vs
        // absolute, `.` or `..` segments) must hash the same, or one texture cooks twice under
        // two names. Canonicalisation can fail for a path that does not exist; fall back to the
        // path as given rather than dropping the component.
        std::string PackedMetallicRoughnessIdentity(const std::filesystem::path& metallicPath,
                                                    const std::filesystem::path& roughnessPath,
                                                    f32 metallicFallback,
                                                    f32 roughnessFallback,
                                                    f32 metallicScale,
                                                    f32 roughnessScale)
        {
            const auto canonical = [](const std::filesystem::path& p)
            {
                if (p.empty())
                    return std::string{};
                std::error_code ec;
                const std::filesystem::path c = std::filesystem::weakly_canonical(p, ec);
                return ec ? p.generic_string() : c.generic_string();
            };

            return "packed_mr|" + canonical(metallicPath) + "|" +
                   canonical(roughnessPath) + "|" +
                   std::to_string(metallicFallback) + "|" +
                   std::to_string(roughnessFallback) + "|" +
                   std::to_string(metallicScale) + "|" +
                   std::to_string(roughnessScale);
        }

        std::optional<std::filesystem::path> CookPackedMetallicRoughnessTexture(
            const std::filesystem::path& metallicPath,
            const std::filesystem::path& roughnessPath,
            f32 metallicFallback,
            f32 roughnessFallback,
            f32 metallicScale,
            f32 roughnessScale)
        {
            const std::string identity = PackedMetallicRoughnessIdentity(
                metallicPath, roughnessPath, metallicFallback, roughnessFallback, metallicScale, roughnessScale);

            return CookRgbaToAssetCache("mr_", identity, /*srgb*/ false,
                                        [&]
                                        {
                                            return BuildPackedMetallicRoughnessPixels(
                                                metallicPath, roughnessPath, metallicFallback,
                                                roughnessFallback, metallicScale, roughnessScale);
                                        });
        }
    } // namespace

    Ref<Texture2D> LoadEmbeddedModelTexture(const aiTexture* embedded, const std::string& modelSourcePath,
                                            const std::string& assimpTextureRef, bool srgb)
    {
        // COOK FIRST: an embedded texture written into the asset cache gains a
        // path (and, where a project is mounted, an AssetHandle), so
        // ImportedMaterialCodec can persist it through both the .omesh cache and
        // the asset pack. Without this the material comes back from either
        // container with no maps.
        // Loading it back off the cooked file (rather than keeping the
        // in-memory decode) is deliberate: the texture we hand out is then
        // byte-for-byte the one the codec will resolve later, so the editor
        // session and a reload cannot disagree.
        Ref<Texture2D> texture;
        if (auto cooked = CookEmbeddedTexture(embedded, modelSourcePath, assimpTextureRef, srgb))
        {
            texture = Texture2D::Create(cooked->string(), srgb);
            if (texture && !texture->IsLoaded())
                texture = nullptr;
        }
        // The cook failed (no writable cache directory, or an undecodable
        // bitmap): fall back to the GPU-only decode. Renders correctly this
        // session; simply cannot persist — and the cache-write site drops the
        // whole material table rather than storing a reference to it.
        if (!texture)
            texture = CreateTextureFromEmbedded(embedded, srgb);
        return texture;
    }

    Model::Model(const std::string& path, const TextureOverride& textureOverride, bool flipUV)
        : m_TextureOverride(textureOverride.HasAnyTexture() ? std::optional<TextureOverride>(textureOverride) : std::nullopt),
          m_FlipUV(flipUV)
    {
        LoadModel(path, textureOverride, flipUV);
    }

    void Model::LoadModel(const std::string& path, const TextureOverride& textureOverride, bool flipUV)
    {
        OLO_PROFILE_FUNCTION();

        // Store texture override and UV flip setting for use in material processing.
        // File-backed Texture2D uploads flip image rows for OpenGL. Legacy OBJ
        // atlases (including the LearnOpenGL backpack fixture) are authored for
        // the opposite V origin, so flip OBJ UVs by default to keep atlas regions
        // aligned with the flipped texture data.
        std::filesystem::path sourcePath(path);
        // Recorded before anything can fail: an embedded texture's cooked asset name is
        // derived from this path, so it must be set on every load route.
        m_SourcePath = path;
        const bool isObjModel = IsObjModelPath(sourcePath);
        const bool effectiveFlipUV = flipUV || isObjModel;
        const std::string cachePrefix = GetStaticMeshCachePrefix(effectiveFlipUV);

        m_TextureOverride = textureOverride.HasAnyTexture() ? std::optional<TextureOverride>(textureOverride) : std::nullopt;
        m_FlipUV = effectiveFlipUV;
        // Per-load state: a reused Model must never inherit the previous file's answer.
        m_SourceIsRigged = false;
        m_MissedTexture = false;

        if (IsModelImportDiagnosticsEnabled())
        {
            OLO_CORE_INFO("Model import diagnostics: path='{}', extension='{}', requestedFlipUV={}, effectiveFlipUV={}, meshCachePrefix='{}'",
                          path,
                          sourcePath.extension().string(),
                          flipUV,
                          effectiveFlipUV,
                          cachePrefix.empty() ? "<default>" : cachePrefix);
        }

        // Try loading geometry from binary cache (skip Assimp for vertex data)
        if (MeshCache::IsMeshCacheValid(sourcePath, cachePrefix))
        {
            auto cachedMesh = MeshCache::LoadMeshFromCache(sourcePath, cachePrefix);
            if (cachedMesh)
            {
                m_Directory = sourcePath.parent_path().string();

                // Carry the cached virtual-geometry DAG blob (#629) back onto the Model.
                // CookVirtualMesh early-outs when m_CookedVirtualMeshBlob is non-empty, and
                // CreateCombinedMeshSource attaches whatever is in it — so without this the
                // blob is silently EMPTY on every warm-cache load, and any Model-based
                // consumer would hand the registry a source with no precooked DAG.
                m_CookedVirtualMeshBlob.Reset();
                const auto cachedBlob = cachedMesh->GetVirtualMeshBlob();
                m_CookedVirtualMeshBlob.Append(cachedBlob.data(), static_cast<i32>(cachedBlob.size()));
                m_CachedCombinedSource = cachedMesh;
                // The cache is the ONLY place a warm load can learn that the source file was
                // rigged: this path never opens the source (since v4 it does not even
                // re-import for materials), and a static import writes no influences to
                // deduce it from. Without this the warm load reports "not rigged" and
                // AssimpMeshImporter keeps routing a character down the static path forever
                // (issue #1272).
                m_SourceIsRigged = cachedMesh->IsSourceRigged();

                // Create individual Mesh objects from submeshes
                cachedMesh->Build();
                for (i32 i = 0; i < cachedMesh->GetSubmeshes().Num(); ++i)
                {
                    m_Meshes.Add(Ref<Mesh>::Create(cachedMesh, static_cast<u32>(i)));
                }

                // Materials: take them from the cache when it has them.
                //
                // The .omesh cache carries the imported materials since format v4
                // (issue #629) — factors, alpha mode/cutoff, flags and per-slot texture
                // references — so a warm load no longer has to re-import the source file
                // just to rebuild them. That re-import (the block below) is a FULL Assimp
                // parse of e.g. Sponza on every warm load; it now only runs for a pre-v4
                // cache (which ReadTimestamp already treats as stale, so in practice never)
                // or when a TextureOverride is in play — an override is per-load state that
                // must NOT come from a cache file keyed only by source path + UV flip
                // (see the matching guard at the cache-write site below).
                //
                // The table is only trusted when it can actually ADDRESS every submesh:
                // every m_MaterialIndex the cached submeshes carry must land on a non-null
                // entry. A short, holed or table-less cache is NOT rendered with — we fall
                // back to the Assimp re-import below, which is slow but correct. Rendering a
                // submesh with the wrong material is worse than re-importing: an opaque
                // submesh that lands on an alpha-masked entry whose albedo failed to load
                // gets discarded by the cutoff and VANISHES from the frame (issue #629).
                bool materialsFromCache = false;
                if (!m_TextureOverride && !cachedMesh->GetImportedMaterials().empty())
                {
                    const auto& cachedMaterials = cachedMesh->GetImportedMaterials();
                    const auto& cachedSubmeshes = cachedMesh->GetSubmeshes();

                    bool tableAddressesEverySubmesh = true;
                    for (i32 i = 0; i < cachedSubmeshes.Num(); ++i)
                    {
                        const u32 matIdx = cachedSubmeshes[i].m_MaterialIndex;
                        // UINT32_MAX is the importer's "this submesh had no material" sentinel;
                        // it legitimately falls through to the caller's default.
                        if (matIdx == UINT32_MAX)
                        {
                            continue;
                        }
                        if (matIdx >= static_cast<u32>(cachedMaterials.size()) || !cachedMaterials[matIdx])
                        {
                            OLO_CORE_WARN("Model::LoadModel: cached material table does not address submesh {} "
                                          "(materialIndex={}, table size={}) — re-importing materials from '{}'",
                                          i, matIdx, cachedMaterials.size(), path);
                            tableAddressesEverySubmesh = false;
                            break;
                        }
                    }

                    if (tableAddressesEverySubmesh)
                    {
                        m_Materials.Reset();
                        m_Materials.Append(cachedMaterials.data(), static_cast<i32>(cachedMaterials.size()));
                        materialsFromCache = true;
                    }
                }

                // Load materials from the source file.
                //
                // Fresh load runs ProcessNode under aiProcess_PreTransformVertices
                // with the hierarchy preserved, so m_Meshes ends up in the DFS
                // order that ProcessNode visits.
                // CreateCombinedMeshSource writes submeshes in that same order and
                // copies each one's DEDUPLICATED material index (ProcessMesh resolved
                // it through m_MaterialIndexMap). To rebuild an array those indices
                // address, we must reproduce that same deduplication here — one entry
                // per UNIQUE aiMaterial, in first-visit DFS order (#629). Rebuilding
                // one entry per mesh instead (what this did before) produced an array
                // the cached indices no longer address, so warm and cold loads resolved
                // different materials. To do it we must:
                //   (a) re-import with the same flags and keep-hierarchy property
                //       so the tree we walk matches the cold path, and
                //   (b) walk that tree in DFS order — never use scene->mMeshes
                //       flat order, which can differ from DFS visit order.
                if (!materialsFromCache)
                {
                    // The same flags and properties as the fresh import below — otherwise the
                    // tree we walk here visits a different number/order of submeshes than
                    // CreateCombinedMeshSource saw on the cold path, and material indices
                    // drift. FindInvalidData and SortByPType can prune meshes, so a mismatch
                    // breaks the 1:1 m_Meshes[i] ↔ DFS-mesh[i] mapping the rebuild relies on.
                    Assimp::Importer importer;
                    ConfigureStaticImporter(importer);
                    const aiScene* scene = ReadSceneWithSmoothNormals(importer, path, kStaticImportFlags);
                    if (scene && scene->mRootNode)
                    {
                        TArray<u32> sceneMeshIndices;
                        sceneMeshIndices.Reserve(static_cast<sizet>(m_Meshes.Num()));

                        const auto collectDFS = [](const aiNode* node, TArray<u32>& out, auto&& self) -> void
                        {
                            for (u32 i = 0; i < node->mNumMeshes; ++i)
                                out.Add(node->mMeshes[i]);
                            for (u32 i = 0; i < node->mNumChildren; ++i)
                                self(node->mChildren[i], out, self);
                        };
                        collectDFS(scene->mRootNode, sceneMeshIndices, collectDFS);

                        // Deduplicate exactly as ProcessMesh does on the cold path: one
                        // entry per UNIQUE aiMaterial, in order of first DFS appearance.
                        // The cached submeshes' m_MaterialIndex values index THIS array.
                        m_Materials.Reset();
                        m_MaterialIndexMap.clear();
                        const auto numToProcess = std::min<sizet>(sceneMeshIndices.Num(), static_cast<sizet>(m_Meshes.Num()));
                        for (sizet i = 0; i < numToProcess; ++i)
                        {
                            const u32 sceneMeshIdx = sceneMeshIndices[i];
                            if (sceneMeshIdx >= scene->mNumMeshes)
                                continue;
                            const u32 matIdx = scene->mMeshes[sceneMeshIdx]->mMaterialIndex;
                            if (matIdx >= scene->mNumMaterials)
                                continue;
                            if (m_MaterialIndexMap.contains(matIdx))
                                continue;
                            m_MaterialIndexMap[matIdx] = static_cast<u32>(m_Materials.Num());
                            m_Materials.Add(ProcessMaterial(scene->mMaterials[matIdx], scene));
                        }

                        if (sceneMeshIndices.Num() != static_cast<sizet>(m_Meshes.Num()))
                        {
                            OLO_CORE_WARN("Model::LoadModel: cache has {} submeshes but DFS walk produced {} — "
                                          "some submeshes will resolve to a default material. Stale cache?",
                                          static_cast<sizet>(m_Meshes.Num()), sceneMeshIndices.Num());
                        }
                    }
                    else
                    {
                        OLO_CORE_WARN("Model::LoadModel: Failed to load materials from '{}' for cached geometry", path);
                        m_Materials.Reset(); // every submesh resolves to the caller's default
                    }
                }

                CalculateBounds();

                OLO_CORE_TRACE("Model::LoadModel: Loaded {} meshes from cache '{}'", static_cast<sizet>(m_Meshes.Num()), cachePrefix.empty() ? "<default>" : cachePrefix);

                // Diagnostic: per-submesh material resolution. Mirrors the
                // path Scene.cpp will take at render time, so what we print
                // here is what the GPU will see. Gated to keep the log quiet
                // for normal loads; set OLO_MODEL_IMPORT_DIAGNOSTICS=1 to enable.
                if (IsModelImportDiagnosticsEnabled())
                {
                    for (sizet i = 0; i < static_cast<sizet>(m_Meshes.Num()); ++i)
                    {
                        if (!m_Meshes[i])
                            continue;
                        const auto& sub = m_Meshes[i]->GetSubmesh();
                        const u32 matIdx = sub.m_MaterialIndex;
                        const bool inRange = matIdx < static_cast<sizet>(m_Materials.Num());
                        const std::string matName = (inRange && m_Materials[matIdx]) ? m_Materials[matIdx]->GetName().ToStdString() : "<oob>";
                        OLO_CORE_INFO("Model: cache submesh[{}] '{}' -> matIdx={} ({})",
                                      i, sub.m_NodeName.IsEmpty() ? "<unnamed>" : *sub.m_NodeName,
                                      matIdx, matName);
                    }
                }
                return;
            }
        }

        // Create an instance of the Importer class
        Assimp::Importer importer;
        ConfigureStaticImporter(importer);

        // Parse first, post-process second — two calls where there used to be one ReadFile,
        // and NOT an extra parse: ApplyPostProcessing runs the steps on the scene ReadFile
        // already built.
        //
        // The split exists because aiProcess_PreTransformVertices DISCARDS bones and
        // animations (that is what makes it safe for static meshes), so by the time the
        // processed scene reaches ProcessNode there is nothing left to say the file was
        // rigged. Reading the raw scene here is the only place in this importer where
        // aiMesh::mNumBones is still populated — and that one bit is what routes the file to
        // AnimatedModel and what the .omesh cache persists for the next, warm load
        // (issue #1272). Model still imports no bone DATA; it only records that there was
        // some.
        const aiScene* scene = importer.ReadFile(AssimpPath(path), 0);
        if (!scene || scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE || !scene->mRootNode)
        {
            OLO_CORE_ERROR("ASSIMP Error: {0}", importer.GetErrorString());
            return;
        }

        u32 lineOrPointMeshes = 0;
        u32 triangleMeshes = 0;
        for (u32 i = 0; i < scene->mNumMeshes; ++i)
        {
            const aiMesh* rawMesh = scene->mMeshes[i];
            // Bones, or morph targets: either is data only AnimatedModel imports, and
            // aiProcess_PreTransformVertices discards both. A file with morph targets and
            // no skeleton (a sail, a flag, a face sculpt) used to come through here and
            // reach its MeshComponent as a mesh that could not be deformed.
            m_SourceIsRigged = m_SourceIsRigged || rawMesh->mNumBones > 0 || rawMesh->mNumAnimMeshes > 0;
            if ((rawMesh->mPrimitiveTypes & (aiPrimitiveType_LINE | aiPrimitiveType_POINT)) != 0)
            {
                ++lineOrPointMeshes;
            }
            if ((rawMesh->mPrimitiveTypes & (aiPrimitiveType_TRIANGLE | aiPrimitiveType_POLYGON)) != 0)
            {
                ++triangleMeshes;
            }
        }
        if (scene->mNumMeshes > 0 && triangleMeshes == 0)
        {
            // SortByPType would remove every mesh and Assimp would fail with "No meshes
            // remaining"; say what the file actually is instead.
            OLO_CORE_ERROR("Model::LoadModel: '{}' has no triangle or polygon primitives ({} mesh(es), all lines or "
                           "points) — there is nothing to import as a static mesh",
                           path, scene->mNumMeshes);
            return;
        }
        if (lineOrPointMeshes > 0)
        {
            // SortByPType + AI_CONFIG_PP_SBP_REMOVE drops them below (ConfigureStaticImporter).
            OLO_CORE_WARN("Model::LoadModel: '{}' has line or point primitives in {} of {} mesh(es). The static "
                          "importer draws triangles only, so those primitives are dropped.",
                          path, lineOrPointMeshes, scene->mNumMeshes);
        }

        // aiProcess_GenSmoothNormals alone gives every shared vertex of an indexed (glTF)
        // mesh one face's normal; generate them on the raw scene instead (AssimpSmoothNormals.h).
        GenerateMissingSmoothNormals(importer);
        scene = importer.ApplyPostProcessing(kStaticImportFlags);

        // Check for errors
        if (!scene || scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE || !scene->mRootNode)
        {
            OLO_CORE_ERROR("ASSIMP Error: {0}", importer.GetErrorString());
            return;
        }

        // Store the directory path
        m_Directory = std::filesystem::path(path).parent_path().string();

        OLO_CORE_TRACE("Loading model: {0} ({1} meshes, {2} materials, flipUV={3})", path, scene->mNumMeshes, scene->mNumMaterials, m_FlipUV);

        // Reserve space for expected number of meshes and materials to reduce allocations
        m_Meshes.Reserve(scene->mNumMeshes);
        m_Materials.Reserve(scene->mNumMaterials);

        // Pre-size the material index map to reduce rehashing overhead
        m_MaterialIndexMap.reserve(scene->mNumMaterials);

        // Process all the nodes recursively
        ProcessNode(scene->mRootNode, scene);

        // Calculate bounding volumes for the entire model
        CalculateBounds();

        // Save geometry to binary cache for next load. Cook the virtualized-
        // geometry cluster DAG first (issue #629) so the cache's VirtualMesh
        // section — and any MeshSource this Model hands out afterwards —
        // carries it and VirtualMeshRegistry never rebuilds from raw geometry.
        {
            auto combinedMeshSource = CreateCombinedMeshSource();
            if (combinedMeshSource)
            {
                CookVirtualMesh(*combinedMeshSource);
                if (!m_CookedVirtualMeshBlob.IsEmpty())
                {
                    combinedMeshSource->SetVirtualMeshBlob(m_CookedVirtualMeshBlob);
                }

                // The .omesh now also carries the imported materials (v4, issue #629) — but a
                // TextureOverride is per-LOAD state, and the cache file is keyed only by source
                // path + UV flip. Writing override-baked materials into it would hand them to
                // the next, non-overridden load of the same model. So ship the geometry and
                // omit the materials; that load then re-imports them from the source file (the
                // pre-v4 behaviour) instead of inheriting someone else's textures.
                // The MeshSource here is a cache-only copy on this path, so clearing is local.
                //
                // The second reason to omit them is a texture the codec cannot REFERENCE
                // (issue #791). ImportedMaterialCodec describes a texture by asset handle or
                // source path; one that has neither — an embedded bitmap whose cook failed —
                // encodes as an empty slot, so the warm load silently comes back with fewer
                // maps than the cold import produced. Dropping the table sends the next load
                // down the Assimp re-import branch above: slower, but it reproduces the cold
                // result exactly. A cache that is slow is a cost; a cache that is wrong on
                // the second run only is a bug that reads as a flaky test.
                if (m_TextureOverride || !RenderCommand::IsDeviceAvailable())
                {
                    // Without a device the import skipped every map (LoadMaterialTextures), so the
                    // table has empty slots; cache the geometry only, and the next load with a
                    // device re-imports the materials with their maps (#1930).
                    combinedMeshSource->SetImportedMaterials({});
                }
                else if (m_MissedTexture)
                {
                    // The table has an empty slot where the file was missing or unreadable. Cached,
                    // it would keep the material untextured after the file is repaired, because
                    // nothing else makes this cache entry stale.
                    combinedMeshSource->SetImportedMaterials({});
                }
                else if (!ImportedMaterialCodec::CanPersistEveryTexture(combinedMeshSource->GetImportedMaterials()))
                {
                    OLO_CORE_WARN("Model::LoadModel: '{}' has a material texture with no asset handle and no source "
                                  "path, so the imported-material table cannot round-trip the .omesh cache — writing "
                                  "the geometry only; the next load re-imports its materials from source",
                                  path);
                    combinedMeshSource->SetImportedMaterials({});
                }
                MeshCache::SaveMeshToCache(sourcePath, *combinedMeshSource, cachePrefix);
            }
        }

        OLO_CORE_TRACE("Model loaded successfully: {0} meshes processed", static_cast<sizet>(m_Meshes.Num()));
    }

    void Model::ProcessNode(const aiNode* node, const aiScene* scene)
    {
        OLO_PROFILE_FUNCTION();

        // Process all the node's meshes (if any)
        for (u32 i = 0; i < node->mNumMeshes; ++i)
        {
            const aiMesh* mesh = scene->mMeshes[node->mMeshes[i]];
            m_Meshes.Add(ProcessMesh(mesh, scene));
        }

        // Then do the same for each of its children
        for (u32 i = 0; i < node->mNumChildren; ++i)
        {
            ProcessNode(node->mChildren[i], scene);
        }
    }

    Ref<Mesh> Model::ProcessMesh(const aiMesh* mesh, const aiScene* scene)
    {
        OLO_PROFILE_FUNCTION();

        TArray<Vertex> vertices;
        TArray<u32> indices;

        // Reserve space to reduce allocations during mesh processing
        vertices.SetNum(mesh->mNumVertices, EAllowShrinking::No); // Use resize so we can write in parallel
        indices.Reserve(mesh->mNumFaces * 3);                     // Assuming triangulated mesh

        // Threshold for parallel vertex processing
        constexpr u32 PARALLEL_VERTEX_THRESHOLD = 1024;
        const bool flipUV = m_FlipUV;
        const bool hasNormals = mesh->HasNormals();
        const bool hasTexCoords = mesh->mTextureCoords[0] != nullptr;

        if (mesh->mNumVertices >= PARALLEL_VERTEX_THRESHOLD)
        {
            // Process vertices in parallel
            ParallelFor(
                "Model::ProcessMesh::Vertices",
                static_cast<i32>(mesh->mNumVertices),
                256, // MinBatchSize
                [&vertices, mesh, flipUV, hasNormals, hasTexCoords](i32 i)
                {
                    Vertex& vertex = vertices[i];

                    // Process vertex positions, normals and texture coordinates
                    vertex.Position = glm::vec3(
                        mesh->mVertices[i].x,
                        mesh->mVertices[i].y,
                        mesh->mVertices[i].z);

                    if (hasNormals)
                    {
                        vertex.Normal = glm::vec3(
                            mesh->mNormals[i].x,
                            mesh->mNormals[i].y,
                            mesh->mNormals[i].z);
                    }

                    if (hasTexCoords)
                    {
                        vertex.TexCoord = glm::vec2(
                            mesh->mTextureCoords[0][i].x,
                            mesh->mTextureCoords[0][i].y);

                        if (flipUV)
                        {
                            vertex.TexCoord.y = 1.0f - vertex.TexCoord.y;
                        }
                    }
                    else
                    {
                        vertex.TexCoord = glm::vec2(0.0f, 0.0f);
                    }
                });
        }
        else
        {
            // Process vertices sequentially for small meshes
            for (u32 i = 0; i < mesh->mNumVertices; ++i)
            {
                Vertex& vertex = vertices[i];

                vertex.Position = glm::vec3(
                    mesh->mVertices[i].x,
                    mesh->mVertices[i].y,
                    mesh->mVertices[i].z);

                if (hasNormals)
                {
                    vertex.Normal = glm::vec3(
                        mesh->mNormals[i].x,
                        mesh->mNormals[i].y,
                        mesh->mNormals[i].z);
                }

                if (hasTexCoords)
                {
                    vertex.TexCoord = glm::vec2(
                        mesh->mTextureCoords[0][i].x,
                        mesh->mTextureCoords[0][i].y);

                    if (flipUV)
                    {
                        vertex.TexCoord.y = 1.0f - vertex.TexCoord.y;
                    }
                }
                else
                {
                    vertex.TexCoord = glm::vec2(0.0f, 0.0f);
                }
            }
        }

        // kStaticImportFlags removes line and point meshes, so a skipped face here means that
        // guarantee broke — worth an error, not a silent gap in the mesh.
        if (const u32 skippedFaces = AppendTriangleIndices(*mesh, indices); skippedFaces > 0)
        {
            OLO_CORE_ERROR("Model::ProcessMesh: mesh '{}' has {} non-triangle face(s) out of {} — skipped; "
                           "the static import should have removed them",
                           mesh->mName.C_Str(), skippedFaces, mesh->mNumFaces);
        }

        if (mesh->mMaterialIndex < scene->mNumMaterials)
        {
            const aiMaterial* material = scene->mMaterials[mesh->mMaterialIndex];

            // Check if we already processed this material
            auto mapIt = m_MaterialIndexMap.find(mesh->mMaterialIndex);
            if (mapIt == m_MaterialIndexMap.end())
            {
                // Check for potential overflow before casting to u32
                if (static_cast<sizet>(m_Materials.Num()) >= UINT32_MAX)
                {
                    OLO_CORE_ERROR("Model: Material count exceeds u32 maximum ({}), cannot add more materials", UINT32_MAX);
                    return nullptr; // Early return to prevent overflow
                }

                // Add new material and create mapping
                u32 newMaterialIndex = static_cast<u32>(m_Materials.Num());
                m_Materials.Add(ProcessMaterial(material, scene));
                m_MaterialIndexMap[mesh->mMaterialIndex] = newMaterialIndex;
            }
        }

        // Store sizes before moving to avoid undefined behavior
        const sizet indexCount = indices.Num();
        const sizet vertexCount = vertices.Num();

        // Check for potential overflow before creating meshSource and moving data
        if (indexCount > UINT32_MAX)
        {
            OLO_CORE_ERROR("Model: Index count exceeds u32 maximum ({}), mesh too large", UINT32_MAX);
            return nullptr;
        }
        if (vertexCount > UINT32_MAX)
        {
            OLO_CORE_ERROR("Model: Vertex count exceeds u32 maximum ({}), mesh too large", UINT32_MAX);
            return nullptr;
        }

        auto meshSource = Ref<MeshSource>::Create(std::move(vertices), std::move(indices));

        // Create a default submesh for the entire mesh
        Submesh submesh;
        submesh.m_BaseVertex = 0;
        submesh.m_BaseIndex = 0;

        // Use stored sizes since vectors have been moved
        submesh.m_IndexCount = static_cast<u32>(indexCount);
        submesh.m_VertexCount = static_cast<u32>(vertexCount);

        // Use mapped material index with bounds checking
        if (auto mapIt = m_MaterialIndexMap.find(mesh->mMaterialIndex); mapIt != m_MaterialIndexMap.end() && mapIt->second < static_cast<sizet>(m_Materials.Num()))
        {
            submesh.m_MaterialIndex = mapIt->second;
        }
        else
        {
            // Always use sentinel value for missing/invalid materials
            submesh.m_MaterialIndex = UINT32_MAX;
            OLO_CORE_WARN("Model: Invalid or missing material mapping for mesh '{}', using fallback", mesh->mName.C_Str());
        }

        submesh.m_IsRigged = false;
        submesh.m_NodeName = mesh->mName.C_Str();
        meshSource->AddSubmesh(submesh);

        // Build() internally calls OptimizeMesh before uploading to GPU
        meshSource->Build();

        // ...EXCEPT with no graphics device (OloServer, a headless cook): Build()
        // then returns before optimizing, yet CreateCombinedMeshSource marks the
        // concatenation pre-optimized. The cache and the asset pack would then
        // hold a different surface than a device-side import, and the pack
        // refuses a non-canonical index buffer (#1223). Optimize here, as
        // AnimatedModel::ProcessMesh does, so every path yields the same surface.
        if (!meshSource->IsBuilt() && !meshSource->IsPreOptimized())
        {
            // Only a stream OptimizeMesh accepted is optimized; recording a refused one as
            // such would let every warm load skip the check (#1440).
            meshSource->SetPreOptimized(MeshOptimization::OptimizeMesh(*meshSource));
        }

        // Create Mesh objects for all submeshes in the MeshSource
        // Note: Currently each Assimp mesh creates one submesh, but this future-proofs
        // for cases where a MeshSource might have multiple submeshes
        const auto& submeshes = meshSource->GetSubmeshes();
        Ref<Mesh> primaryMesh = Ref<Mesh>::Create(meshSource, 0);

        // If there are additional submeshes, we should handle them
        // For now, we'll just return the primary mesh since the current Assimp processing
        // creates one submesh per Assimp mesh. Future enhancement: modify calling code
        // to handle multiple meshes per MeshSource
        if (submeshes.Num() > 1)
        {
            OLO_CORE_WARN("Model: MeshSource has {} submeshes but only returning first. Consider updating Model loading to handle multiple submeshes per MeshSource.", submeshes.Num());
        }

        return primaryMesh;
    }

    TArray<Ref<Texture2D>> Model::LoadMaterialTextures(const aiMaterial* mat, const aiTextureType type, const aiScene* scene, i32 semanticIndex)
    {
        OLO_PROFILE_FUNCTION();

        TArray<Ref<Texture2D>> textures;

        // Without a graphics device there is nothing to create a texture on: a headless
        // import (the asset validator, a server) reads geometry and material factors only.
        // Texture2D::Create would dereference the missing context (#1930).
        if (!RenderCommand::IsDeviceAvailable())
        {
            return textures;
        }

        // Albedo/base-color/emissive textures encode authored colour in sRGB;
        // the GPU should convert to linear on sample. Normal / metallic /
        // roughness / AO / height maps store linear-space data already and
        // must stay non-sRGB or the PBR math would be off by a gamma curve.
        const bool srgb = (type == aiTextureType_DIFFUSE ||
                           type == aiTextureType_BASE_COLOR ||
                           type == aiTextureType_EMISSIVE);
        // Cache key suffix: the colour-space is part of the texture's GPU
        // identity, so two callers asking for the same on-disk path under
        // different sRGB intents must not share the cached Ref. Suffix lives
        // alongside the path in the key, not as a separate map, so the rest
        // of the cache logic stays unchanged.
        const std::string_view srgbSuffix = srgb ? "|srgb" : "|linear";

        // THE SEMANTIC INDEX, when the caller named one.
        //
        // Both glTF volume/transmission textures land on
        // aiTextureType_TRANSMISSION and are told apart ONLY by semantic index:
        // 0 is KHR_materials_transmission's map, 1 is KHR_materials_volume's
        // THICKNESS map (issue #1242).
        //
        // ITERATING GetTextureCount CANNOT REACH INDEX 1, and that is the trap
        // GltfPhysicalMaterial.cpp already documents: GetTextureCount returns
        // how MANY textures carry the semantic, not the highest index in use. A
        // material with a thickness map and no transmission map has count 1, so
        // the plain loop below probes index 0 -- which is absent -- and reports
        // "no texture" about a material that has one.
        //
        // So a caller that wants a specific index says so, and gets exactly that
        // index probed rather than a count-derived guess.
        TArray<u32> semanticIndices;
        if (semanticIndex >= 0)
        {
            semanticIndices.Add(static_cast<u32>(semanticIndex));
        }
        else
        {
            for (u32 i = 0; i < mat->GetTextureCount(type); ++i)
                semanticIndices.Add(i);
        }

        for (const u32 i : semanticIndices)
        {
            aiString str;
            // CHECKED, unlike the count-driven path where the index is known to
            // exist by construction. An explicitly named index may simply be
            // absent, and an unchecked GetTexture leaves `str` untouched -- which
            // would then be read as a path and reported as a load failure rather
            // than as "this material has no such map".
            if (mat->GetTexture(type, i, &str) != AI_SUCCESS || str.length == 0)
                continue;

            // glTF / FBX embed textures inside the file and reference them
            // via Assimp's "*N" URI (asterisk + index into aiScene::mTextures).
            // GetEmbeddedTexture handles both that form and an embedded
            // texture's mFilename match, so we can route both cases through
            // the same decode helper. If the path is a real filesystem URI
            // we fall through to the on-disk loader below.
            if (scene && str.length > 0)
            {
                if (const aiTexture* embedded = scene->GetEmbeddedTexture(str.C_Str()))
                {
                    const std::string cacheKey = std::string{ "embedded|" } + str.C_Str() + std::string(srgbSuffix);
                    if (auto it = m_LoadedTextures.find(cacheKey); it != m_LoadedTextures.end())
                    {
                        textures.Add(it->second);
                        continue;
                    }

                    const Ref<Texture2D> texture =
                        LoadEmbeddedModelTexture(embedded, m_SourcePath.ToStdString(), str.C_Str(), srgb);

                    if (texture && texture->IsLoaded())
                    {
                        m_LoadedTextures[cacheKey] = texture;
                        textures.Add(texture);
                    }
                    else
                    {
                        OLO_CORE_WARN("Model::LoadMaterialTextures: Failed to decode embedded texture '{}'", str.C_Str());
                    }
                    continue;
                }
            }

            std::filesystem::path relativePath = str.C_Str();

            // Before any load attempt: the reference must resolve inside the model's folder or the
            // project's asset directory, the same rule AnimatedModel uses, so a malformed model
            // file cannot reach anywhere else (ModelTexturePath.h).
            std::string refusal;
            const auto resolvedPath = ModelTexturePath::Resolve(std::filesystem::path(m_Directory.ToStdString()), relativePath,
                                                                Project::GetActive() ? std::filesystem::path(Project::GetAssetDirectory()) : std::filesystem::path(), refusal);
            if (!resolvedPath)
            {
                OLO_CORE_WARN("Model::LoadMaterialTextures: Rejecting texture path '{}': {}", relativePath.string(), refusal);
                continue;
            }

            std::filesystem::path texturePath = *resolvedPath;

            // A model file often names a texture that is not where it says: a folder
            // from the authoring machine, or a format converted after export
            // (cerberus.fbx references Textures\Cerberus_A.tga; the repo ships
            // cerberus_A.png beside it). Look for the same file name, any image
            // extension, case-insensitively, in the referenced folder and then the
            // model's own, and say which file stands in for the missing one.
            if (std::error_code existsError; !std::filesystem::exists(texturePath, existsError))
            {
                const std::filesystem::path modelDirectory(m_Directory.ToStdString());
                std::filesystem::path relocated = FindTextureInDirectory(texturePath.parent_path(), relativePath.filename());
                if (relocated.empty())
                    relocated = FindTextureInDirectory(modelDirectory, relativePath.filename());
                if (!relocated.empty())
                {
                    OLO_CORE_WARN("Model '{}': texture '{}' does not exist; using '{}', the image with the same name "
                                  "in the model's folder",
                                  m_SourcePath.ToView(), relativePath.generic_string(), relocated.generic_string());
                    texturePath = relocated;
                }
            }
            const std::string texturePathStr = texturePath.string() + std::string(srgbSuffix);

            if (!m_LoadedTextures.contains(texturePathStr))
            {
                Ref<Texture2D> texture = Texture2D::CreateShared(texturePath.string(), srgb);

                if (texture && texture->IsLoaded())
                {
                    m_LoadedTextures[texturePathStr] = texture;
                    textures.Add(texture);
                }
                else
                {
                    // Fallback: FBX files often embed absolute or nested relative paths
                    // that don't match the filesystem. Try just the filename in the model directory.
                    std::filesystem::path filenameOnly = relativePath.filename();
                    std::filesystem::path fallbackPath = std::filesystem::path(m_Directory.ToStdString()) / filenameOnly;
                    const std::string fallbackPathStr = fallbackPath.string() + std::string(srgbSuffix);

                    bool loaded = false;

                    if (fallbackPathStr != texturePathStr && !m_LoadedTextures.contains(fallbackPathStr))
                    {
                        OLO_CORE_WARN("Model::LoadMaterialTextures: '{}' not found, trying fallback '{}'",
                                      texturePath.string(), fallbackPath.string());
                        auto fallbackTexture = Texture2D::CreateShared(fallbackPath.string(), srgb);
                        if (fallbackTexture && fallbackTexture->IsLoaded())
                        {
                            m_LoadedTextures[fallbackPathStr] = fallbackTexture;
                            textures.Add(fallbackTexture);
                            loaded = true;
                        }
                    }
                    else if (m_LoadedTextures.contains(fallbackPathStr))
                    {
                        textures.Add(m_LoadedTextures[fallbackPathStr]);
                        loaded = true;
                    }
                    else
                    {
                        // No additional handling required.
                    }

                    // Fallback: scan model directory for case-insensitive stem match with any image extension.
                    // Handles FBX referencing .tga when the actual file is .png, and case mismatches on Linux.
                    if (!loaded)
                    {
                        auto discovered = FindTextureInDirectory(std::filesystem::path(m_Directory.ToStdString()), filenameOnly);
                        if (!discovered.empty())
                        {
                            const std::string discoveredStr = discovered.string() + std::string(srgbSuffix);
                            OLO_CORE_WARN("Model::LoadMaterialTextures: Discovered '{}' via directory scan for '{}'",
                                          discovered.string(), filenameOnly.string());
                            if (m_LoadedTextures.contains(discoveredStr))
                            {
                                textures.Add(m_LoadedTextures[discoveredStr]);
                                loaded = true;
                            }
                            else
                            {
                                auto discoveredTexture = Texture2D::CreateShared(discovered.string(), srgb);
                                if (discoveredTexture && discoveredTexture->IsLoaded())
                                {
                                    m_LoadedTextures[discoveredStr] = discoveredTexture;
                                    textures.Add(discoveredTexture);
                                    loaded = true;
                                }
                            }
                        }
                    }

                    if (!loaded)
                    {
                        m_MissedTexture = true;
                        OLO_CORE_WARN("Model::LoadMaterialTextures: Failed to load texture '{}' (tried original, filename-only, and directory scan)",
                                      texturePath.string());
                    }
                }
            }
            else
            {
                textures.Add(m_LoadedTextures[texturePathStr]);
            }
        }

        return textures;
    }

    Ref<Material> Model::ProcessMaterial(const aiMaterial* mat, const aiScene* scene)
    {
        aiString name;
        mat->Get(AI_MATKEY_NAME, name);
        std::string materialName = name.length > 0 ? name.C_Str() : "PBR Model Material";

        // Get base color factor
        aiColor3D baseColor(1.0f, 1.0f, 1.0f);
        mat->Get(AI_MATKEY_COLOR_DIFFUSE, baseColor);

        // Get metallic and roughness factors
        float metallic = 0.0f;
        float roughness = 0.5f;
        const bool hasMetallicFactor = mat->Get(AI_MATKEY_METALLIC_FACTOR, metallic) == AI_SUCCESS;
        const bool hasRoughnessFactor = mat->Get(AI_MATKEY_ROUGHNESS_FACTOR, roughness) == AI_SUCCESS;

        // If texture overrides are used, set base color to white so texture colors come through properly
        glm::vec3 finalBaseColor = glm::vec3(baseColor.r, baseColor.g, baseColor.b);
        if (m_TextureOverride && !m_TextureOverride->AlbedoPath.IsEmpty())
        {
            finalBaseColor = glm::vec3(1.0f, 1.0f, 1.0f);
        }

        auto materialRef = Material::CreatePBR(
            materialName,
            finalBaseColor,
            metallic,
            roughness);

        // glTF alpha mode + cutoff. Assimp surfaces these from the gltf2 importer
        // via dedicated keys; legacy formats simply don't set them, leaving the
        // material at the Opaque default.
        if (aiString alphaModeStr; mat->Get(AI_MATKEY_GLTF_ALPHAMODE, alphaModeStr) == AI_SUCCESS)
        {
            std::string_view mode(alphaModeStr.C_Str(), alphaModeStr.length);
            if (mode == "MASK")
            {
                materialRef->SetAlphaMode(AlphaMode::Mask);
            }
            else if (mode == "BLEND")
            {
                materialRef->SetAlphaMode(AlphaMode::Blend);
                materialRef->SetFlag(MaterialFlag::Blend, true);
            }
            else
            {
                // No additional handling required.
            }
        }

        if (f32 alphaCutoff = 0.5f; mat->Get(AI_MATKEY_GLTF_ALPHACUTOFF, alphaCutoff) == AI_SUCCESS)
        {
            materialRef->SetAlphaCutoff(alphaCutoff);
        }

        // Double-sided: glTF "doubleSided": true maps to assimp's TWOSIDED key.
        if (i32 twoSided = 0; mat->Get(AI_MATKEY_TWOSIDED, twoSided) == AI_SUCCESS && twoSided != 0)
        {
            materialRef->SetFlag(MaterialFlag::TwoSided, true);
        }

        // Physical glTF material extensions: KHR_materials_transmission,
        // _ior and _volume (issue #970). Shared with the AnimatedModel import
        // route so a static and a skinned copy of the same asset shade
        // identically; a format that sets none of them is untouched.
        ImportGltfPhysicalMaterial(mat, *materialRef);

        // Load PBR textures - prioritize overrides if provided
        // Track the albedo filename for PBR companion texture discovery
        std::filesystem::path albedoFilename;
        const auto modelDirectory = std::filesystem::path(m_Directory.ToStdString());

        // Cache key includes the sRGB intent so a path loaded as linear here
        // doesn't collide with the same path loaded as sRGB by
        // LoadMaterialTextures (or vice versa). Today's call sites both pass
        // srgb=false (auto-discovered normal / AO companions); the parameter
        // exists so future callers can opt in without changing the lambda.
        const auto loadTextureFromPath = [this](const std::filesystem::path& texturePath, bool srgb = false) -> Ref<Texture2D>
        {
            if (texturePath.empty())
                return nullptr;

            const auto texturePathStr = texturePath.string();
            const std::string cacheKey = texturePathStr + (srgb ? "|srgb" : "|linear");
            if (auto it = m_LoadedTextures.find(cacheKey); it != m_LoadedTextures.end())
                return it->second;

            if (auto texture = Texture2D::CreateShared(texturePathStr, srgb); texture && texture->IsLoaded())
            {
                m_LoadedTextures[cacheKey] = texture;
                return texture;
            }

            OLO_CORE_WARN("Model: Failed to load discovered material texture '{}'", texturePathStr);
            return nullptr;
        };

        const auto getFirstTexturePath = [](const TArray<Ref<Texture2D>>& textures) -> std::filesystem::path
        {
            if (!textures.IsEmpty() && textures[0])
                return std::filesystem::path(textures[0]->GetPath());
            return {};
        };

        // Albedo/Diffuse textures
        if (m_TextureOverride && !m_TextureOverride->AlbedoPath.IsEmpty())
        {
            auto overrideTexture = Texture2D::Create(m_TextureOverride->AlbedoPath.ToStdString(), /*srgb=*/true);
            if (overrideTexture && overrideTexture->IsLoaded())
            {
                materialRef->SetAlbedoMap(overrideTexture);
            }
        }
        else
        {
            // Fall back to FBX textures
            auto albedoMaps = LoadMaterialTextures(mat, aiTextureType_DIFFUSE, scene);
            if (albedoMaps.IsEmpty())
            {
                // Try base color for newer PBR materials
                albedoMaps = LoadMaterialTextures(mat, aiTextureType_BASE_COLOR, scene);
            }
            if (!albedoMaps.IsEmpty())
            {
                materialRef->SetAlbedoMap(albedoMaps[0]);
                // Remember albedo filename for companion discovery below
                albedoFilename = albedoMaps[0]->GetPath();
            }
        }

        // Metallic/Roughness textures
        if (m_TextureOverride && !m_TextureOverride->MetallicPath.IsEmpty())
        {
            auto overrideTexture = Texture2D::Create(m_TextureOverride->MetallicPath.ToStdString());
            if (overrideTexture && overrideTexture->IsLoaded())
            {
                materialRef->SetMetallicRoughnessMap(overrideTexture);
                if (!hasMetallicFactor)
                    materialRef->SetMetallicFactor(1.0f);
                if (!hasRoughnessFactor)
                    materialRef->SetRoughnessFactor(1.0f);
            }
        }
        else
        {
            // Fall back to FBX textures
            auto metallicRoughnessMaps = LoadMaterialTextures(mat, aiTextureType_METALNESS, scene);
            if (metallicRoughnessMaps.IsEmpty())
            {
                // Try alternative metallic texture types
                metallicRoughnessMaps = LoadMaterialTextures(mat, aiTextureType_REFLECTION, scene);
            }
            if (!metallicRoughnessMaps.IsEmpty())
            {
                materialRef->SetMetallicRoughnessMap(metallicRoughnessMaps[0]);
                if (!hasMetallicFactor)
                    materialRef->SetMetallicFactor(1.0f);
                if (!hasRoughnessFactor)
                    materialRef->SetRoughnessFactor(1.0f);
            }
            else
            {
                std::filesystem::path metallicSourcePath;
                std::filesystem::path roughnessSourcePath;

                if (!albedoFilename.empty())
                {
                    // Auto-discover PBR companions by naming convention (e.g., cerberus_A -> cerberus_M/R).
                    metallicSourcePath = DiscoverPBRCompanion(modelDirectory, albedoFilename.filename(), "_M");
                    roughnessSourcePath = DiscoverPBRCompanion(modelDirectory, albedoFilename.filename(), "_R");
                }

                if (metallicSourcePath.empty())
                    metallicSourcePath = FindFirstTextureByStem(modelDirectory, { "metallic", "metalness", "metal" });
                if (roughnessSourcePath.empty())
                    roughnessSourcePath = FindFirstTextureByStem(modelDirectory, { "roughness", "rough" });

                // Legacy Phong/OBJ materials commonly provide map_Ks instead of metalness.
                // Use it as a best-effort metalness mask so atlas regions such as axe heads
                // and buckles retain high specular/metallic response in the PBR shader.
                if (metallicSourcePath.empty())
                {
                    auto specularMaps = LoadMaterialTextures(mat, aiTextureType_SPECULAR, scene);
                    metallicSourcePath = getFirstTexturePath(specularMaps);
                }

                if (!metallicSourcePath.empty() || !roughnessSourcePath.empty())
                {
                    const auto metallicScale = metallicSourcePath.empty() ? 1.0f : (hasMetallicFactor ? metallic : 1.0f);
                    const auto roughnessScale = roughnessSourcePath.empty() ? 1.0f : (hasRoughnessFactor ? roughness : 1.0f);
                    // Same identity the cook hashes into the filename — one definition, so the
                    // in-session cache and the on-disk cache cannot disagree about what counts
                    // as "the same texture".
                    const auto cacheKey = PackedMetallicRoughnessIdentity(
                        metallicSourcePath, roughnessSourcePath, metallic, roughness, metallicScale, roughnessScale);

                    Ref<Texture2D> packedTexture;
                    if (auto it = m_LoadedTextures.find(cacheKey); it != m_LoadedTextures.end())
                    {
                        packedTexture = it->second;
                    }
                    else
                    {
                        // Cook to a real file, then load it back — deliberately, and for the
                        // same reason the embedded path does it: the texture we hand the
                        // material is then byte-for-byte the one ImportedMaterialCodec will
                        // resolve out of the .omesh later, so this session and a warm reload
                        // cannot disagree. Uploading the packed bytes straight to the GPU (what
                        // this did before) left the texture with no path, so the cache recorded
                        // an empty reference and the warm load lost the map entirely.
                        if (auto cooked = CookPackedMetallicRoughnessTexture(
                                metallicSourcePath,
                                roughnessSourcePath,
                                metallic,
                                roughness,
                                metallicScale,
                                roughnessScale))
                        {
                            packedTexture = Texture2D::CreateShared(cooked->string(), /*srgb*/ false);
                        }
                        if (packedTexture && packedTexture->IsLoaded())
                        {
                            m_LoadedTextures[cacheKey] = packedTexture;
                        }
                    }

                    if (packedTexture && packedTexture->IsLoaded())
                    {
                        OLO_CORE_TRACE("Model: Packed metallic-roughness map for material '{}' (metallic='{}', roughness='{}')",
                                       materialName,
                                       metallicSourcePath.empty() ? "<scalar>" : metallicSourcePath.string(),
                                       roughnessSourcePath.empty() ? "<scalar>" : roughnessSourcePath.string());
                        materialRef->SetMetallicRoughnessMap(packedTexture);
                        materialRef->SetMetallicFactor(1.0f);
                        materialRef->SetRoughnessFactor(1.0f);
                    }
                }
            }
        }

        // Normal textures
        if (m_TextureOverride && !m_TextureOverride->NormalPath.IsEmpty())
        {
            auto overrideTexture = Texture2D::Create(m_TextureOverride->NormalPath.ToStdString());
            if (overrideTexture && overrideTexture->IsLoaded())
            {
                materialRef->SetNormalMap(overrideTexture);
            }
        }
        else
        {
            // Fall back to FBX textures
            auto normalMaps = LoadMaterialTextures(mat, aiTextureType_NORMALS, scene);
            if (normalMaps.IsEmpty())
            {
                // Try height maps as normal maps
                normalMaps = LoadMaterialTextures(mat, aiTextureType_HEIGHT, scene);
            }
            if (!normalMaps.IsEmpty())
            {
                materialRef->SetNormalMap(normalMaps[0]);
            }
            else if (!albedoFilename.empty())
            {
                // Auto-discover normal companion by naming convention (e.g., cerberus_A → cerberus_N)
                auto discovered = DiscoverPBRCompanion(std::filesystem::path(m_Directory.ToStdString()), albedoFilename.filename(), "_N");
                if (discovered.empty())
                    discovered = FindFirstTextureByStem(modelDirectory, { "normal", "normals", "normalmap", "normal_map" });
                if (!discovered.empty())
                {
                    OLO_CORE_TRACE("Model: Auto-discovered normal map '{}' from albedo '{}'", discovered.string(), albedoFilename.string());
                    auto tex = loadTextureFromPath(discovered);
                    if (tex && tex->IsLoaded())
                    {
                        materialRef->SetNormalMap(tex);
                    }
                }
            }
            else
            {
                // No additional handling required.
            }
        }

        // AO textures
        if (m_TextureOverride && !m_TextureOverride->AOPath.IsEmpty())
        {
            auto overrideTexture = Texture2D::Create(m_TextureOverride->AOPath.ToStdString());
            if (overrideTexture && overrideTexture->IsLoaded())
            {
                materialRef->SetAOMap(overrideTexture);
            }
        }
        else if (m_TextureOverride && !m_TextureOverride->RoughnessPath.IsEmpty())
        {
            // Use roughness texture as AO if no dedicated AO texture (common for Cerberus-style models)
            auto overrideTexture = Texture2D::Create(m_TextureOverride->RoughnessPath.ToStdString());
            if (overrideTexture && overrideTexture->IsLoaded())
            {
                materialRef->SetAOMap(overrideTexture);
            }
        }
        else
        {
            // Fall back to FBX textures
            auto aoMaps = LoadMaterialTextures(mat, aiTextureType_AMBIENT_OCCLUSION, scene);
            if (aoMaps.IsEmpty())
            {
                // Try lightmap as AO
                aoMaps = LoadMaterialTextures(mat, aiTextureType_LIGHTMAP, scene);
            }
            if (!aoMaps.IsEmpty())
            {
                materialRef->SetAOMap(aoMaps[0]);
            }
            else if (!albedoFilename.empty())
            {
                auto discovered = DiscoverPBRCompanion(std::filesystem::path(m_Directory.ToStdString()), albedoFilename.filename(), "_AO");
                if (discovered.empty())
                    discovered = FindFirstTextureByStem(modelDirectory, { "ao", "ambient_occlusion", "ambientocclusion", "occlusion" });

                // If no dedicated AO map exists, keep the older roughness-as-AO fallback
                // for assets that only ship a single monochrome detail map.
                if (discovered.empty())
                    discovered = DiscoverPBRCompanion(std::filesystem::path(m_Directory.ToStdString()), albedoFilename.filename(), "_R");
                if (discovered.empty())
                    discovered = FindFirstTextureByStem(modelDirectory, { "roughness", "rough" });

                if (!discovered.empty())
                {
                    OLO_CORE_TRACE("Model: Auto-discovered AO map '{}' from albedo '{}'", discovered.string(), albedoFilename.string());
                    auto tex = loadTextureFromPath(discovered);
                    if (tex && tex->IsLoaded())
                    {
                        materialRef->SetAOMap(tex);
                    }
                }
            }
            else
            {
                // No additional handling required.
            }
        }

        // Emissive textures
        if (m_TextureOverride && !m_TextureOverride->EmissivePath.IsEmpty())
        {
            auto overrideTexture = Texture2D::Create(m_TextureOverride->EmissivePath.ToStdString(), /*srgb=*/true);
            if (overrideTexture && overrideTexture->IsLoaded())
            {
                materialRef->SetEmissiveMap(overrideTexture);
            }
        }
        else
        {
            // Fall back to FBX textures
            auto emissiveMaps = LoadMaterialTextures(mat, aiTextureType_EMISSIVE, scene);
            if (!emissiveMaps.IsEmpty())
            {
                materialRef->SetEmissiveMap(emissiveMaps[0]);
            }
        }

        // THE THICKNESS MAP (issue #1242) — KHR_materials_volume's thickness
        // texture, at semantic index 1 of aiTextureType_TRANSMISSION. Index 1
        // NAMED EXPLICITLY: GetTextureCount cannot reach it, which is why
        // LoadMaterialTextures takes an index at all (see its comment).
        //
        // Linear, not sRGB — it is a thickness, not a colour, and
        // LoadMaterialTextures' srgb test already excludes this semantic.
        //
        // This closes the gap GltfPhysicalMaterial.cpp used to only COUNT:
        // before #1242 a thickness texture raised ThicknessMapsIgnored and was
        // dropped, so an authored ear arrived uniformly thick.
        if (auto thicknessMaps = LoadMaterialTextures(mat, aiTextureType_TRANSMISSION, scene, /*semanticIndex=*/1);
            !thicknessMaps.IsEmpty())
        {
            materialRef->SetThicknessMap(thicknessMaps[0]);
        }
        else if (aiString declared; mat->GetTexture(aiTextureType_TRANSMISSION, 1, &declared) == AI_SUCCESS)
        {
            // DECLARED BUT UNLOADABLE — counted and reported, never absorbed.
            // The consequence is a uniformly thick surface, which renders as a
            // perfectly plausible head; that is exactly why it has to be loud.
            aiString materialName;
            mat->Get(AI_MATKEY_NAME, materialName);
            NoteThicknessMapUnloadable(materialName.C_Str(), materialRef->GetThicknessFactor());
        }

        // Diagnostic: dump which texture ended up in each PBR slot. This is the
        // single best signal for catching material/texture-misbinding bugs: if
        // the axe-head ends up with a cloth diffuse, or an emissive map gets
        // bound to albedo, we see it directly here. Gated behind the
        // OLO_MODEL_IMPORT_DIAGNOSTICS env var so default loads stay quiet.
        if (IsModelImportDiagnosticsEnabled())
        {
            auto pathOrNone = [](const Ref<Texture2D>& t) -> std::string
            {
                if (!t)
                    return "<none>";
                const auto& p = t->GetPath();
                if (p.empty())
                    return "<unnamed>";
                return std::filesystem::path(p).filename().string();
            };
            OLO_CORE_INFO(
                "Model::ProcessMaterial: '{}' albedo='{}' normal='{}' mr='{}' ao='{}' emissive='{}' alphaMode={} twoSided={}",
                materialName,
                pathOrNone(materialRef->GetAlbedoMap()),
                pathOrNone(materialRef->GetNormalMap()),
                pathOrNone(materialRef->GetMetallicRoughnessMap()),
                pathOrNone(materialRef->GetAOMap()),
                pathOrNone(materialRef->GetEmissiveMap()),
                static_cast<i32>(materialRef->GetAlphaMode()),
                materialRef->GetFlag(MaterialFlag::TwoSided) ? "true" : "false");
        }

        // Every map is resolved: a Mask albedo gets its coverage-preserving
        // mip chain now (issue #1441).
        materialRef->PrepareAlphaTestMips();
        return materialRef;
    }

    void Model::CalculateBounds()
    {
        OLO_PROFILE_FUNCTION();

        if (m_Meshes.IsEmpty())
        {
            // Default to a unit cube and sphere around origin if no meshes
            m_BoundingBox = BoundingBox(glm::vec3(-0.5f), glm::vec3(0.5f));
            m_BoundingSphere = BoundingSphere(glm::vec3(0.0f), 0.5f);
            return;
        }

        // Start with the first mesh's bounding volumes
        m_BoundingBox = m_Meshes[0]->GetBoundingBox();
        m_BoundingSphere = m_Meshes[0]->GetBoundingSphere();

        // Expand to include all other meshes
        for (sizet i = 1; i < static_cast<sizet>(m_Meshes.Num()); ++i)
        {
            const BoundingBox& meshBox = m_Meshes[i]->GetBoundingBox();

            // Expand the model's bounding box
            m_BoundingBox.Min = glm::min(m_BoundingBox.Min, meshBox.Min);
            m_BoundingBox.Max = glm::max(m_BoundingBox.Max, meshBox.Max);
        }

        // Recalculate the bounding sphere based on the final bounding box
        glm::vec3 center = (m_BoundingBox.Min + m_BoundingBox.Max) * 0.5f;
        f32 radius = glm::length(m_BoundingBox.Max - center);

        // Add a small margin (5%) to prevent edge cases
        radius *= 1.05f;

        m_BoundingSphere = BoundingSphere(center, radius);
    }

    void Model::GetDrawCommands(const glm::mat4& transform, const Material& material, TArray<CommandPacket*>& outCommands) const
    {
        OLO_PROFILE_FUNCTION();
        outCommands.Reset();
        outCommands.Reserve(static_cast<sizet>(m_Meshes.Num()));

        for (sizet i = 0; i < static_cast<sizet>(m_Meshes.Num()); ++i)
        {
            // Get the submesh to access its material index
            const Submesh& submesh = m_Meshes[i]->GetSubmesh();

            // Use the submesh's material index to look up the correct material
            Material meshMaterial;
            if (submesh.m_MaterialIndex < static_cast<sizet>(m_Materials.Num()) && m_Materials[submesh.m_MaterialIndex])
            {
                meshMaterial = *m_Materials[submesh.m_MaterialIndex];
            }
            else
            {
                meshMaterial = material;
            }

            CommandPacket* cmd = OloEngine::Renderer3D::DrawMesh(m_Meshes[i], transform, meshMaterial);
            if (cmd)
                outCommands.Add(cmd);
        }
    }

    void Model::GetDrawCommands(const glm::mat4& transform, TArray<CommandPacket*>& outCommands) const
    {
        OLO_PROFILE_FUNCTION();
        outCommands.Reset();
        outCommands.Reserve(static_cast<sizet>(m_Meshes.Num()));

        for (sizet i = 0; i < static_cast<sizet>(m_Meshes.Num()); ++i)
        {
            // Get the submesh to access its material index
            const Submesh& submesh = m_Meshes[i]->GetSubmesh();

            // Static default material to avoid repeated allocations
            static Material s_DefaultMaterial = []() -> Material
            {
                auto defaultMaterialRef = Material::CreatePBR("Default PBR", glm::vec3(0.8f), 0.0f, 0.5f);
                if (defaultMaterialRef)
                {
                    return *defaultMaterialRef; // Copy to value type for struct-like access
                }
                else
                {
                    OLO_CORE_ERROR("Model: Failed to create default PBR material, using empty material");
                    return Material{}; // Default constructed material
                }
            }();

            // Use the submesh's material index to look up the correct material
            Material meshMaterial;
            if (submesh.m_MaterialIndex < static_cast<sizet>(m_Materials.Num()) && m_Materials[submesh.m_MaterialIndex])
            {
                meshMaterial = *m_Materials[submesh.m_MaterialIndex];
            }
            else
            {
                // Use the cached static default material
                meshMaterial = s_DefaultMaterial;
            }

            CommandPacket* cmd = OloEngine::Renderer3D::DrawMesh(m_Meshes[i], transform, meshMaterial);
            if (cmd)
                outCommands.Add(cmd);
        }
    }

    void Model::Draw(const glm::mat4& transform, const Material& material) const
    {
        // Material reference is always valid since it's passed by reference
        TArray<CommandPacket*> commands;
        GetDrawCommands(transform, material, commands);
        for (auto* cmd : commands)
        {
            OloEngine::Renderer3D::SubmitPacket(cmd);
        }
    }

    void Model::Draw(const glm::mat4& transform, const Ref<const Material>& material) const
    {
        if (material)
        {
            Draw(transform, *material);
        }
        else
        {
            // Fallback to default Draw behavior when material is null
            TArray<CommandPacket*> commands;
            GetDrawCommands(transform, commands);
            for (auto* cmd : commands)
            {
                OloEngine::Renderer3D::SubmitPacket(cmd);
            }
        }
    }

    void Model::GetDrawCommands(const glm::mat4& transform, const Ref<const Material>& material, TArray<CommandPacket*>& outCommands) const
    {
        if (material)
        {
            GetDrawCommands(transform, *material, outCommands);
        }
        else
        {
            // Log when a null Ref<Material> is received for diagnostics
            OLO_CORE_WARN("GetDrawCommands received null Ref<Material>, falling back to default material handling");
            GetDrawCommands(transform, outCommands);
        }
    }

    void Model::DrawParallel(const glm::mat4& transform, const Material& fallbackMaterial, i32 entityID) const
    {
        DrawParallel(transform, nullptr, fallbackMaterial, entityID);
    }

    void Model::DrawParallel(const glm::mat4& transform, const Material* overrideMaterial,
                             const Material& fallbackMaterial, i32 entityID) const
    {
        DrawParallel(transform, overrideMaterial, fallbackMaterial, entityID, {});
    }

    void Model::DrawParallel(const glm::mat4& transform, const Material* overrideMaterial,
                             const Material& fallbackMaterial, i32 entityID,
                             const std::function<glm::vec4(sizet)>& lightmapRegionForMesh,
                             const MaterialOverrideCache* materialPatches, std::span<const u32> drawLinks) const
    {
        OLO_PROFILE_FUNCTION();

        if (m_Meshes.IsEmpty())
            return;

        // Collect mesh descriptors for parallel submission
        TArray<Renderer3D::MeshSubmitDesc> meshDescriptors;
        meshDescriptors.Reserve(static_cast<sizet>(m_Meshes.Num()));

        for (sizet i = 0; i < static_cast<sizet>(m_Meshes.Num()); ++i)
        {
            if (!m_Meshes[i])
                continue;
            const Submesh& submesh = m_Meshes[i]->GetSubmesh();

            // override -> patched -> imported -> fallback, through the shared
            // resolve (#629, #1533). Borrowed, not copied (#2088): every
            // candidate outlives the submission below -- the override and the
            // fallback are the caller's, the imported material is this model's
            // and the patch lives in the caller's MaterialOverrideCache.
            const Material* imported = (submesh.m_MaterialIndex < static_cast<sizet>(m_Materials.Num()) && m_Materials[submesh.m_MaterialIndex])
                                           ? m_Materials[submesh.m_MaterialIndex].get()
                                           : nullptr;
            const Material& meshMaterial = ResolveSubmeshMaterial(overrideMaterial, ResolveMaterialPatch(materialPatches, imported),
                                                                  imported, fallbackMaterial);

            Renderer3D::MeshSubmitDesc descriptor{
                m_Meshes[i],
                transform,
                &meshMaterial,
                true,    // IsStatic
                entityID // EntityID for picking
            };
            if (i < drawLinks.size())
                descriptor.DrawLink = drawLinks[i];
            // Baked lightmap region for this mesh (issue #867). A model fans one
            // entity out over several MeshSources, so the region is per mesh —
            // and on the warm .omesh path, where every mesh is a submesh view
            // into ONE combined source, the callback hands every mesh the same
            // region, which is exactly right: one source, one unwrap, one region.
            if (lightmapRegionForMesh)
            {
                descriptor.LightmapScaleOffset = lightmapRegionForMesh(i);
            }
            meshDescriptors.Add(std::move(descriptor));
        }

        // Submit all meshes in parallel
        Renderer3D::SubmitMeshesParallel({ meshDescriptors.GetData(), static_cast<sizet>(meshDescriptors.Num()) });
    }

    void Model::DrawParallel(const glm::mat4& transform, i32 entityID) const
    {
        // Static default material
        static Material s_DefaultMaterial = []() -> Material
        {
            if (auto defaultMaterialRef = Material::CreatePBR("Default PBR", glm::vec3(0.8f), 0.0f, 0.5f); defaultMaterialRef)
            {
                return *defaultMaterialRef;
            }
            return Material{};
        }();

        DrawParallel(transform, nullptr, s_DefaultMaterial, entityID);
    }

    Ref<MeshSource> Model::CreateCombinedMeshSource() const
    {
        OLO_PROFILE_FUNCTION();

        if (m_Meshes.IsEmpty())
        {
            OLO_CORE_WARN("Model::CreateCombinedMeshSource: No meshes to combine");
            return nullptr;
        }

        // Warm .omesh path: the cache already holds the COMBINED source, and every
        // m_Meshes[i] is a submesh *view* into it (Ref<Mesh>::Create(cachedMesh, i)) —
        // GetMeshSource() returns that same shared source for all of them. The
        // concatenation loop below copies each mesh's ENTIRE source, so running it here
        // would duplicate the whole model once per submesh (Sponza: 25 x 262k triangles =
        // 6.5M, which blew up the virtual-geometry cook and the GPU arenas). Only the cold
        // path, where every Mesh owns a distinct single-submesh source, may concatenate.
        if (m_CachedCombinedSource)
        {
            Ref<MeshSource> combined = m_CachedCombinedSource;
            combined->SetSourceIsRigged(m_SourceIsRigged);
            combined->SetImportedMaterials(m_Materials);
            if (!m_CookedVirtualMeshBlob.IsEmpty() && combined->GetVirtualMeshBlob().empty())
            {
                combined->SetVirtualMeshBlob(m_CookedVirtualMeshBlob);
            }
            return combined;
        }

        // Calculate total vertex and index counts
        sizet totalVertices = 0;
        sizet totalIndices = 0;
        for (const auto& mesh : m_Meshes)
        {
            if (mesh && mesh->GetMeshSource())
            {
                totalVertices += mesh->GetMeshSource()->GetVertices().Num();
                totalIndices += mesh->GetMeshSource()->GetIndices().Num();
            }
        }

        if (totalVertices == 0)
        {
            OLO_CORE_WARN("Model::CreateCombinedMeshSource: No vertices found in meshes");
            return nullptr;
        }

        // Create combined vertex and index arrays
        TArray<Vertex> combinedVertices;
        TArray<u32> combinedIndices;
        combinedVertices.Reserve(static_cast<i32>(totalVertices));
        combinedIndices.Reserve(static_cast<i32>(totalIndices));

        // Create the combined MeshSource
        auto combinedMeshSource = Ref<MeshSource>::Create();

        u32 baseVertex = 0;
        u32 baseIndex = 0;

        for (sizet meshIdx = 0; meshIdx < static_cast<sizet>(m_Meshes.Num()); ++meshIdx)
        {
            const auto& mesh = m_Meshes[meshIdx];
            if (!mesh || !mesh->GetMeshSource())
            {
                continue;
            }

            const auto& srcMeshSource = mesh->GetMeshSource();
            const auto& srcVertices = srcMeshSource->GetVertices();
            const auto& srcIndices = srcMeshSource->GetIndices();

            // Copy vertices
            for (i32 i = 0; i < srcVertices.Num(); ++i)
            {
                combinedVertices.Add(srcVertices[i]);
            }

            // Copy indices with offset
            for (i32 i = 0; i < srcIndices.Num(); ++i)
            {
                combinedIndices.Add(srcIndices[i] + baseVertex);
            }

            // Create a submesh for this mesh
            Submesh submesh;
            submesh.m_BaseVertex = baseVertex;
            submesh.m_BaseIndex = baseIndex;
            submesh.m_VertexCount = static_cast<u32>(srcVertices.Num());
            submesh.m_IndexCount = static_cast<u32>(srcIndices.Num());
            // Carry the SOURCE submesh's material index across verbatim. ProcessMesh already
            // resolved it through m_MaterialIndexMap, so it indexes the DEDUPLICATED
            // m_Materials array (or is UINT32_MAX when the mesh had no material).
            //
            // This used to be `meshIdx` ("one material slot per submesh"), i.e. an index into a
            // DIFFERENT array than the deduplicated m_Materials that ships alongside it.
            // The keep-hierarchy import now yields multiple node references sharing a
            // material, so `meshIdx` would index off the end into engine-default grey.
            // Take the submesh's already-deduplicated index instead. Issue #629.
            const auto srcSubmeshIndex = static_cast<i32>(mesh->GetSubmeshIndex());
            submesh.m_MaterialIndex = (srcSubmeshIndex >= 0 && srcSubmeshIndex < srcMeshSource->GetSubmeshes().Num())
                                          ? srcMeshSource->GetSubmeshes()[srcSubmeshIndex].m_MaterialIndex
                                          : UINT32_MAX;
            submesh.m_IsRigged = false;
            submesh.m_NodeName = "Mesh_" + std::to_string(meshIdx);

            // Copy submesh bounding box if available
            if (!srcMeshSource->GetSubmeshes().IsEmpty())
            {
                submesh.m_BoundingBox = srcMeshSource->GetSubmeshes()[0].m_BoundingBox;
            }

            combinedMeshSource->GetSubmeshes().Add(submesh);

            baseVertex += static_cast<u32>(srcVertices.Num());
            baseIndex += static_cast<u32>(srcIndices.Num());
        }

        // Set the combined vertex and index data
        combinedMeshSource->GetVertices() = std::move(combinedVertices);
        combinedMeshSource->GetIndices() = std::move(combinedIndices);

        // NOTE: Do NOT call Build() here — this MeshSource is only used for cache serialization,
        // not rendering. Build() would re-run OptimizeMesh on already-optimized data, corrupting
        // submesh base vertex/index offsets.
        //
        // Each per-mesh source normally had OptimizeMesh applied in ProcessMesh::Build, so the
        // concatenated data is effectively pre-optimized. Mark it so on cache reload Build() skips
        // OptimizeMesh — running it on multi-submesh combined data has been observed to scramble
        // UVs/indices across submeshes (AnimatedModel does the same thing for the same reason).
        //
        // But only when EVERY source really was: one whose stream OptimizeMesh refused is
        // neither built nor pre-optimized, and marking the concatenation optimized would let
        // the warm load upload it unchecked (#1440). Same rule as AnimatedModel's
        // CombineMeshSourcesForCache.
        bool everySourceOptimized = true;
        for (const auto& mesh : m_Meshes)
        {
            if (mesh && mesh->GetMeshSource() && !mesh->GetMeshSource()->IsPreOptimized() && !mesh->GetMeshSource()->IsBuilt())
            {
                everySourceOptimized = false;
                break;
            }
        }
        combinedMeshSource->SetPreOptimized(everySourceOptimized);

        // Carry the "source file had bones" observation onto the result so it reaches both
        // the .omesh writer (FlagSourceRigged) and AssimpMeshImporter's routing check.
        combinedMeshSource->SetSourceIsRigged(m_SourceIsRigged);

        // Attach the virtualized-geometry cook if LoadModel produced one, so
        // the MeshSource returned to asset loaders matches the cached one.
        if (!m_CookedVirtualMeshBlob.IsEmpty())
        {
            combinedMeshSource->SetVirtualMeshBlob(m_CookedVirtualMeshBlob);
        }

        // Carry the imported materials across. Submesh::m_MaterialIndex already indexes
        // m_Materials (see the DFS-order contract above), so the MeshSource asset becomes
        // self-sufficient: a consumer holding only a MeshSource handle can resolve the
        // per-submesh material without re-importing the source file. Without this, every
        // MeshSource-handle consumer (MeshComponent, VirtualMeshComponent) fell back to
        // the flat engine-default material and rendered untextured grey.
        combinedMeshSource->SetImportedMaterials(m_Materials);

        OLO_CORE_INFO("Model::CreateCombinedMeshSource: Combined {} meshes into {} vertices, {} indices, {} submeshes",
                      static_cast<sizet>(m_Meshes.Num()), combinedMeshSource->GetVertices().Num(),
                      combinedMeshSource->GetIndices().Num(), combinedMeshSource->GetSubmeshes().Num());

        return combinedMeshSource;
    }

    void Model::CookVirtualMesh(const MeshSource& combined)
    {
        OLO_PROFILE_FUNCTION();

        if (!m_CookedVirtualMeshBlob.IsEmpty())
        {
            return; // already cooked for this Model
        }

        // Skinned meshes deform at runtime, so a static cluster DAG would be wrong for them.
        // Multi-submesh sources ARE supported: BuildSet produces one DAG per submesh so a
        // cluster never spans a material boundary.
        if (combined.HasSkeleton() || !combined.GetBoneInfo().IsEmpty())
        {
            return;
        }

        // Below this the runtime build is effectively free, so a cook section
        // would only bloat the cache.
        constexpr u32 kMinCookTriangles = 128;
        u32 const triangleCount = static_cast<u32>(combined.GetIndices().Num()) / 3u;
        if (triangleCount < kMinCookTriangles)
        {
            return;
        }

        // The cook is the single most expensive step of a cold import for a large model, and it
        // is otherwise invisible — timing it here is what makes a builder change's cost (or win)
        // measurable from a plain editor run instead of a profiler session (issue #685).
        auto const cookStart = std::chrono::steady_clock::now();
        VirtualMeshSet const built = VirtualMeshBuilder::BuildSet(combined);
        auto const cookMs = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - cookStart).count();

        if (!built.IsValid())
        {
            OLO_CORE_WARN("Model::CookVirtualMesh: cluster-DAG build failed ({} triangles) — "
                          "the mesh will fall back to a runtime build if used virtually",
                          triangleCount);
            return;
        }

        m_CookedVirtualMeshBlob.Append(VirtualMeshSerializer::SerializeSetToBlob(built));
        OLO_CORE_INFO("Model::CookVirtualMesh: cooked {} triangles into {} part(s) / {} clusters ({} KB) in {:.1f} ms",
                      triangleCount, built.Parts.Num(), built.TotalClusters(),
                      static_cast<sizet>(m_CookedVirtualMeshBlob.Num()) / 1024, cookMs);
    }
} // namespace OloEngine
