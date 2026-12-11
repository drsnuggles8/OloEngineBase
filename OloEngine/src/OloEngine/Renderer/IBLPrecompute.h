#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/SphericalHarmonics.h"
#include "OloEngine/Renderer/TextureCubemap.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/UniformBuffer.h"

#include <array>

namespace OloEngine
{
    class ShaderLibrary;

    // Forward declaration for enhanced IBL configuration
    struct IBLConfiguration;

    class IBLPrecompute
    {
      public:
        // The roughness levels GeneratePrefilterMapAdvanced writes (mips 0 to 4,
        // roughness 0 to 1); the levels below them stay unwritten.
        static constexpr u32 PrefilterMipLevels = 5;

        // What BlendCubemaps draws into, kept by its caller so a blend each
        // frame reuses one framebuffer per mip size and one parameter block.
        struct CubemapBlendTargets
        {
            std::array<Ref<Framebuffer>, 16> PerMip;
            Ref<UniformBuffer> Params;
        };

        // Release the lazily-created static cube mesh. Must run before the
        // graphics context dies: the mesh's vertex arrays are VMA
        // allocations, and a static Ref surviving into vmaDestroyAllocator
        // is the Vulkan close-crash shape (#691).
        static void Shutdown();

        // IBL generation methods with configurable quality. A missing bake
        // shader logs an error and leaves the target unbaked.
        static void GenerateIrradianceMapAdvanced(const Ref<TextureCubemap>& environmentMap,
                                                  const Ref<TextureCubemap>& irradianceMap,
                                                  ShaderLibrary& shaderLibrary,
                                                  const IBLConfiguration& config);

        // Spherical-harmonics path for the IBL diffuse irradiance map.
        //
        // Reads back the source cubemap on the CPU, projects it to a 9-coefficient
        // L2 SH basis (Ramamoorthi-Hanrahan "An Efficient Representation for
        // Irradiance Environment Maps"), applies the analytic cosine-lobe band
        // scaling to convert radiance SH into irradiance SH, uploads the
        // coefficients to UBO_SH_COEFFICIENTS, and rasterises the output cubemap
        // via the IrradianceFromSH shader — bit-compatible output layout with
        // the Monte-Carlo convolution path so no PBR shader changes are needed.
        //
        // Returns the irradiance-scaled SH so callers (tests) can validate.
        // Returns a zeroed SHCoefficients on failure.
        static SHCoefficients GenerateIrradianceMapFromSH(const Ref<TextureCubemap>& environmentMap,
                                                          const Ref<TextureCubemap>& irradianceMap,
                                                          ShaderLibrary& shaderLibrary,
                                                          const IBLConfiguration& config);

        // Helper: read back a cubemap's mip-0 face data and project to L2 SH.
        // Returned coefficients are *radiance* SH (no cosine-lobe scaling) so
        // they match LightProbeBaker::ProjectToSH semantics. Callers that need
        // irradiance must apply Ramamoorthi's per-band constants themselves.
        // Exposed here (rather than as a private detail of GenerateIrradianceMapFromSH)
        // because the projection is independently testable without a render context.
        static SHCoefficients ProjectCubemapToSH(const Ref<TextureCubemap>& environmentMap);
        static void GeneratePrefilterMapAdvanced(const Ref<TextureCubemap>& environmentMap,
                                                 const Ref<TextureCubemap>& prefilterMap,
                                                 ShaderLibrary& shaderLibrary,
                                                 const IBLConfiguration& config);
        // Writes mix(from, to, factor) into `target` for mip levels
        // [0, mipLevels) (issue #1993: a time-of-day sky blends the IBL maps of
        // its two keyframe bakes). All three cubemaps share size and mip chain.
        // Returns false, with an error logged, when the CubemapBlend shader or a
        // target cannot be had; `target` is then left as it was.
        [[nodiscard]] static bool BlendCubemaps(const Ref<TextureCubemap>& from, const Ref<TextureCubemap>& to, f32 factor,
                                                const Ref<TextureCubemap>& target, u32 mipLevels,
                                                ShaderLibrary& shaderLibrary, CubemapBlendTargets& targets);

        static void GenerateBRDFLutAdvanced(const Ref<Texture2D>& brdfLutMap,
                                            ShaderLibrary& shaderLibrary,
                                            const IBLConfiguration& config);

        // Convert equirectangular HDR to cubemap
        static Ref<TextureCubemap> ConvertEquirectangularToCubemap(const std::string& filePath, ShaderLibrary& shaderLibrary, u32 resolution = 512);

        // Utility to create cubemap from 6 face images
        static Ref<TextureCubemap> CreateCubemapFromFaces(std::span<const FString> facePaths);

        // What the cubemap bakes (environment conversion, irradiance, prefilter,
        // the sky bake) and the BRDF table bake draw into. One definition for
        // the bake's framebuffer and for the pipeline declaration that requests
        // its pipelines ahead of the bake (#1669): the declaration is a format
        // list, so a second copy of this would drift from the bake unseen.
        [[nodiscard]] static FramebufferAttachmentSpecification CubemapBakeAttachments()
        {
            return { FramebufferTextureFormat::RGBA32F, FramebufferTextureFormat::Depth };
        }
        [[nodiscard]] static FramebufferAttachmentSpecification LutBakeAttachments()
        {
            return { FramebufferTextureFormat::RG32F, FramebufferTextureFormat::Depth };
        }

      private:
        // Render to cubemap helper. Serial, one pass per face by design — the
        // engine's single GL context rules out a multithreaded bake, and the
        // bake is fragment-bound and disk-cached; see the definition for the
        // full rationale.
        static void RenderToCubemap(const Ref<TextureCubemap>& cubemap, const Ref<Shader>& shader,
                                    const Ref<Mesh>& cubeMesh, u32 mipLevel = 0);
        // The same into a caller's framebuffer of the mip's size.
        static void RenderToCubemap(const Ref<TextureCubemap>& cubemap, const Ref<Shader>& shader,
                                    const Ref<Mesh>& cubeMesh, u32 mipLevel, Ref<Framebuffer> framebuffer);

        // Render to texture helper
        static void RenderToTexture(const Ref<Texture2D>& texture, const Ref<Shader>& shader);

        // Get cube mesh for rendering
        static const Ref<Mesh>& GetCubeMesh();

        // Cached meshes
        static Ref<Mesh> s_CubeMesh;
    };
} // namespace OloEngine
