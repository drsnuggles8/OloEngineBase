#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Core/DebugLevers.h"
#include <format>
#include <optional>
#include "OloEngine/Renderer/IBLPrecompute.h"
#include "OloEngine/Renderer/CaptureStateGuard.h"
#include "OloEngine/Renderer/EnvironmentMap.h" // For IBLConfiguration
#include "OloEngine/Renderer/LightProbeBaker.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/Renderer.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/ShaderLibrary.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"

#include <stb_image/stb_image.h>
#include <stb_image/stb_image_write.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace OloEngine
{
    // Static member definitions
    Ref<Mesh> IBLPrecompute::s_CubeMesh = nullptr;

    // File-scope (not function-local) so IBLPrecompute::Shutdown can release
    // it before the graphics context dies — a function-local static Ref is
    // unreachable from Shutdown and its destructor runs at static-destruction
    // time, after the binding-state/root-object singletons it unregisters
    // from may already be gone (review finding, #691).
    static Ref<UniformBuffer> s_IBLCameraUBO = nullptr;

    // Helper method to update camera matrices UBO for IBL rendering
    static void UpdateIBLCameraUBO(const glm::mat4& view, const glm::mat4& projection)
    {
        if (!s_IBLCameraUBO)
        {
            s_IBLCameraUBO = UniformBuffer::Create(
                ShaderBindingLayout::CameraUBO::GetSize(),
                ShaderBindingLayout::UBO_CAMERA, "CameraMatrices", "Camera");
        }

        // Prepare camera data.
        // A8 seam, CAPTURE flavour (z remap, no y flip): these cube faces are
        // addressed by DIRECTION, not screen uv, so the y flip would only
        // store each face row-mirrored relative to the GL bake. Same reasoning
        // as DDGI's capture atlas. Dormant today (IBL bakes are GL-only) but
        // the right flavour costs nothing and nothing would fail later.
        ShaderBindingLayout::CameraUBO cameraData;
        cameraData.ViewProjection = RHI::AdjustCaptureProjectionForBackend(projection * view);
        cameraData.View = view;
        cameraData.Projection = RHI::AdjustCaptureProjectionForBackend(projection);
        cameraData.Position = glm::vec3(0.0f); // IBL rendering is done from origin
        cameraData.Pad0 = 0.0f;
        // Capture flavour's reconstruction sibling = the raw matrix (#691).
        cameraData.ProjectionForReconstruction = projection;

        // Scene rendering may have bound a different buffer to UBO_CAMERA since
        // the one-time creation above; SetData (glNamedBufferSubData) only
        // updates the buffer contents without touching the binding point.
        s_IBLCameraUBO->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());
        s_IBLCameraUBO->Bind();
    }

    Ref<TextureCubemap> IBLPrecompute::ConvertEquirectangularToCubemap(const std::string& filePath, ShaderLibrary& shaderLibrary, u32 resolution)
    {
        OLO_PROFILE_FUNCTION();
        OLO_CORE_INFO("Converting equirectangular HDR to cubemap: {}", filePath);

        // Load HDR image, bottom row first.
        //
        // The THREAD-LOCAL setter, not the global one, and that is the whole of
        // this fix. stb resolves the flag as
        //     set ? local : global
        // where `set` latches to 1 the first time ANY code on this thread calls
        // stbi_set_flip_vertically_on_load_thread — permanently, for the life of
        // the thread. Every other loader in this engine uses the _thread setter
        // (TextureSerializer, OpenGLTextureCubemap, TextureCompression), so by the
        // time a scene bakes an environment map the latch is long since set and
        // the global call here did nothing at all. The HDR loaded top-row-first,
        // SampleSphericalMap maps +Y to v = 1, and the baked cubemap came out
        // UPSIDE DOWN: looking up showed the floor and looking down the ceiling.
        //
        // It was intermittent in exactly the way that is hardest to place. A
        // process that baked the environment before it loaded any other texture
        // still saw the global flag, so the same scene rendered correctly or
        // inverted depending only on load order — "some scenes look wrong".
        //
        // Toggling the global flag is not a way to test this: with the latch set,
        // true and false produce a byte-identical frame.
        i32 width, height, channels;
        stbi_set_flip_vertically_on_load_thread(1);
        f32* data = stbi_loadf(filePath.c_str(), &width, &height, &channels, 0);
        stbi_set_flip_vertically_on_load_thread(0); // restore; the latch stays set either way

        // OLO_ENV_BAKE_DUMP diagnostics (#797): CPU-side ground truth of the loaded HDR.
        if (data != nullptr && Levers::EnvironmentBakeDump())
        {
            // Skip non-finite texels in the mean but COUNT them — a NaN-laden
            // source is itself a finding, and one NaN would otherwise poison
            // the printed mean into uselessness.
            f64 srcSum[3] = {};
            sizet srcNonFinite = 0;
            const sizet srcTexels = static_cast<sizet>(width) * height;
            for (sizet i = 0; i < srcTexels; ++i)
                for (int c = 0; c < 3 && c < channels; ++c)
                {
                    const f32 v = data[i * channels + c];
                    if (std::isfinite(v))
                        srcSum[c] += v;
                    else
                        ++srcNonFinite;
                }
            OLO_CORE_INFO("[EnvBakeDump] SOURCE {}x{} ch={} mean HDR = ({:.3f}, {:.3f}, {:.3f}), {} non-finite",
                          width, height, channels, srcSum[0] / srcTexels, srcSum[1] / srcTexels,
                          srcSum[2] / srcTexels, srcNonFinite);
            if (channels >= 3)
            {
                const sizet center = (static_cast<sizet>(height / 2) * width + width / 2) * channels;
                OLO_CORE_INFO("[EnvBakeDump] SOURCE center texel = ({:.3f}, {:.3f}, {:.3f})", data[center],
                              data[center + 1], data[center + 2]);
            }
        }

        if (!data)
        {
            OLO_CORE_ERROR("Failed to load HDR image: {}", filePath);
            return nullptr;
        }

        // Create HDR texture from loaded data
        TextureSpecification hdrSpec;
        hdrSpec.Width = width;
        hdrSpec.Height = height;
        hdrSpec.Format = channels == 3 ? ImageFormat::RGB32F : ImageFormat::RGBA32F;
        hdrSpec.GenerateMips = false;

        auto hdrTexture = Texture2D::Create(hdrSpec);
        hdrTexture->SetData(data, width * height * channels * sizeof(f32));

        // OLO_ENV_BAKE_DUMP diagnostics (#797): read the UPLOADED texture back — splits a
        // broken upload from a broken bake.
        if (Levers::EnvironmentBakeDump())
        {
            TArray64<u8> up;
            if (hdrTexture->GetData(up, 0) && !up.IsEmpty())
            {
                // memcpy decode — reading the byte buffer through a
                // reinterpret_cast<const f32*> is an aliasing violation.
                TArray64<f32> upf(up.Num() / sizeof(f32));
                std::memcpy(upf.GetData(), up.GetData(), upf.Num() * sizeof(f32));
                const sizet upCount = upf.Num();
                const int upCh = static_cast<int>(upCount / (static_cast<sizet>(width) * height));
                f64 upSum[3] = {};
                const sizet upTexels = static_cast<sizet>(width) * height;
                for (sizet i = 0; i < upTexels && upCh >= 3; ++i)
                    for (int c = 0; c < 3; ++c)
                    {
                        if (const f32 v = upf[i * upCh + c]; std::isfinite(v))
                            upSum[c] += v;
                    }
                OLO_CORE_INFO("[EnvBakeDump] UPLOADED texture readback: {} floats ({} ch) mean = ({:.3f}, {:.3f}, {:.3f})",
                              upCount, upCh, upSum[0] / upTexels, upSum[1] / upTexels, upSum[2] / upTexels);
            }
            else
            {
                OLO_CORE_ERROR("[EnvBakeDump] UPLOADED texture readback FAILED or empty");
            }
        }

        stbi_image_free(data);

        // Create cubemap. Allocate a full mip chain: the advanced specular/diffuse
        // IBL passes read this map at coarser mips (chosen per importance sample)
        // to suppress fireflies from bright HDR pixels. The chain is populated from
        // mip 0 via GenerateMipmaps() once the faces are rendered below.
        CubemapSpecification cubemapSpec;
        cubemapSpec.Width = resolution;
        cubemapSpec.Height = resolution;
        cubemapSpec.Format = ImageFormat::RGBA32F;
        cubemapSpec.GenerateMips = true;

        auto cubemap = TextureCubemap::Create(cubemapSpec);

        // Get shader for conversion
        if (!shaderLibrary.Exists("EquirectangularToCubemap"))
        {
            OLO_CORE_ERROR("IBLPrecompute::ConvertEquirectangularToCubemap: EquirectangularToCubemap shader not found");
            return nullptr;
        }

        auto shader = shaderLibrary.Get("EquirectangularToCubemap");

        // Build the cube mesh BEFORE publishing the HDR texture: mesh build is
        // a GPU-resource path, and any bind it performs must not land after
        // the unit-0 publish below (#797's framebuffer-creation clobber was
        // exactly this shape, one step later).
        auto cubeMesh = GetCubeMesh();

        // Bind HDR texture
        HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_DIFFUSE,
                                                 hdrTexture->GetRHIHandle(),
                                                 RHI::HeapSlotLifetime::Persistent);

        // Render to cubemap (fills mip 0 of each face), then build the mip chain
        // for the advanced IBL passes' mip-biased sampling.
        RenderToCubemap(cubemap, shader, cubeMesh);
        cubemap->GenerateMipmaps();

        // OLO_ENV_BAKE_DUMP diagnostics (#797): dump per-face means + face PNGs when
        // OLO_ENV_BAKE_DUMP is set, to localize the GL-white-environment bug.
        if (const std::optional<std::string> dumpDir = Levers::EnvironmentBakeDump())
        {
            for (u32 face = 0; face < 6; ++face)
            {
                TArray64<u8> faceData;
                if (!cubemap->GetFaceData(face, faceData, 0))
                {
                    OLO_CORE_ERROR("[EnvBakeDump] face {} readback FAILED", face);
                    continue;
                }
                const auto* px = reinterpret_cast<const f32*>(faceData.GetData());
                const sizet texels = faceData.Num() / (4 * sizeof(f32));
                f64 sum[3] = {};
                for (sizet i = 0; i < texels; ++i)
                {
                    sum[0] += px[i * 4 + 0];
                    sum[1] += px[i * 4 + 1];
                    sum[2] += px[i * 4 + 2];
                }
                OLO_CORE_INFO("[EnvBakeDump] face {}: {} texels, mean HDR = ({:.3f}, {:.3f}, {:.3f})", face, texels,
                              sum[0] / texels, sum[1] / texels, sum[2] / texels);
                // Tonemapped PNG for eyeballing
                TArray64<u8> ldr(texels * 3);
                for (sizet i = 0; i < texels; ++i)
                {
                    for (int c = 0; c < 3; ++c)
                    {
                        const f32 v = px[i * 4 + c];
                        const f32 tm = std::pow(v / (1.0f + v), 1.0f / 2.2f);
                        ldr[i * 3 + c] = static_cast<u8>(std::clamp(tm, 0.0f, 1.0f) * 255.0f);
                    }
                }
                const u32 side = cubemap->GetWidth();
                const std::string path = std::format("{}/face{}.png", *dumpDir, face);
                stbi_write_png(path.c_str(), static_cast<int>(side), static_cast<int>(side), 3, ldr.GetData(),
                               static_cast<int>(side * 3));
            }
        }

        OLO_CORE_INFO("Equirectangular to cubemap conversion complete");
        return cubemap;
    }

    Ref<TextureCubemap> IBLPrecompute::CreateCubemapFromFaces(std::span<const FString> facePaths)
    {
        OLO_PROFILE_FUNCTION();

        if (facePaths.size() != 6)
        {
            OLO_CORE_ERROR("IBLPrecompute::CreateCubemapFromFaces: Expected 6 face paths, got {}", facePaths.size());
            return nullptr;
        }

        return TextureCubemap::Create(facePaths);
    }

    // The cubemap bake is intentionally a serial, one-pass-per-face render.
    //
    // Why not multithread it: the engine renders on a single OpenGL 4.6
    // context, so GL commands for the six faces cannot be submitted from
    // multiple threads. A former IBLConfiguration::EnableMultithreading flag
    // promised exactly that and was a permanent no-op (no code ever read it);
    // it has been removed rather than left to mislead.
    //
    // Why not single-pass layered rendering: the genuine single-context win
    // would be drawing all six faces in one pass via a geometry shader writing
    // gl_Layer into a whole-cubemap attachment. But the shaderc->SPIR-V shader
    // pipeline here only supports vertex/fragment/tess stages (there is no
    // geometry stage anywhere in the project), and the bake is fragment-bound
    // (Monte-Carlo importance sampling, up to 2048 samples per texel) — layered
    // rendering would cut only the per-face CPU draw/FBO overhead, not the
    // dominant per-texel sampling cost. The bake is also a cold path: it runs
    // once per unique (environment, IBLConfiguration) and is then served from
    // IBLCache on disk. So the serial per-face loop below is by design.
    void IBLPrecompute::RenderToCubemap(const Ref<TextureCubemap>& cubemap, const Ref<Shader>& shader,
                                        const Ref<Mesh>& cubeMesh, u32 mipLevel)
    {
        // A framebuffer for this mip's faces
        FramebufferSpecification fbSpec;
        fbSpec.Width = cubemap->GetWidth() >> mipLevel;
        fbSpec.Height = cubemap->GetHeight() >> mipLevel;
        fbSpec.Attachments = CubemapBakeAttachments();
        RenderToCubemap(cubemap, shader, cubeMesh, mipLevel, Framebuffer::Create(fbSpec));
    }

    void IBLPrecompute::RenderToCubemap(const Ref<TextureCubemap>& cubemap, const Ref<Shader>& shader,
                                        const Ref<Mesh>& cubeMesh, u32 mipLevel, Ref<Framebuffer> framebuffer)
    {
        OLO_PROFILE_FUNCTION();

        if (!framebuffer)
        {
            OLO_CORE_ERROR("IBLPrecompute::RenderToCubemap: no framebuffer for mip {}; the level is left unwritten", mipLevel);
            return;
        }

        // Calculate viewport size for this mip level
        u32 mipWidth = cubemap->GetWidth() >> mipLevel;
        u32 mipHeight = cubemap->GetHeight() >> mipLevel;

        // View matrices for each face
        const glm::mat4 captureViews[] = {
            glm::lookAt(glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f)),  // +X
            glm::lookAt(glm::vec3(0.0f), glm::vec3(-1.0f, 0.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f)), // -X
            glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f)),   // +Y
            glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f)), // -Y
            glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0.0f, -1.0f, 0.0f)),  // +Z
            glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, -1.0f, 0.0f))  // -Z
        };

        const glm::mat4 captureProjection = glm::perspective(glm::radians(90.0f), 1.0f, 0.1f, 10.0f);

        // UpdateIBLCameraUBO below displaces the frame's camera block from the
        // frame-published camera binding; it goes back on every exit (#1687).
        const CommandDispatch::ScopedFrameCameraRestore restoreFrameCamera;

        // Store previous stencil state and disable for IBL rendering
        bool wasStencilTestEnabled = RenderCommand::IsStencilTestEnabled();
        if (wasStencilTestEnabled)
            RenderCommand::DisableStencilTest();
        // The cube is drawn from the inside under the convolution's own
        // culling, depth and blend state, never the caller's.
        const ScopedFullCoverDrawState drawState;

        shader->Bind();

        for (u32 i = 0; i < 6; ++i)
        {
            // Update camera matrices UBO for this face
            UpdateIBLCameraUBO(captureViews[i], captureProjection);

            // Bind framebuffer and render to it
            framebuffer->Bind();
            RenderCommand::SetViewport(0, 0, mipWidth, mipHeight);
            RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });

            // Clear framebuffer
            RenderCommand::ClearColorAndDepth();

            // Render cube to framebuffer
            auto vertexArray = cubeMesh->GetVertexArray();
            vertexArray->Bind();
            HeapBinding::FlushOffsets();
            RenderCommand::DrawIndexed(vertexArray);

            // Now copy from framebuffer to cubemap face. Both operands are
            // identities (issue #691): the source is the framebuffer's
            // colour attachment, the destination the cubemap's own object.
            RenderCommand::CopyImageSubDataFull(
                framebuffer->GetColorAttachmentHandle(0), RendererAPI::TextureTargetType::Texture2D, 0, 0,
                cubemap->GetRHIHandle(), RendererAPI::TextureTargetType::TextureCubeMap, static_cast<i32>(mipLevel), static_cast<i32>(i),
                mipWidth, mipHeight);
        }

        framebuffer->Unbind();

        // Restore previous stencil state
        if (wasStencilTestEnabled)
            RenderCommand::EnableStencilTest();
    }

    void IBLPrecompute::RenderToTexture(const Ref<Texture2D>& texture, const Ref<Shader>& shader)
    {
        OLO_PROFILE_FUNCTION();

        // Create framebuffer for rendering to texture
        FramebufferSpecification fbSpec;
        fbSpec.Width = texture->GetWidth();
        fbSpec.Height = texture->GetHeight();
        fbSpec.Attachments = LutBakeAttachments();

        auto framebuffer = Framebuffer::Create(fbSpec);

        // Store previous stencil state and disable for IBL rendering
        bool wasStencilTestEnabled = RenderCommand::IsStencilTestEnabled();
        if (wasStencilTestEnabled)
            RenderCommand::DisableStencilTest();
        // One fullscreen triangle: front-face culling took the whole table
        // away. Its own state, never the caller's.
        const ScopedFullCoverDrawState drawState;

        // Bind framebuffer and set viewport
        framebuffer->Bind();
        RenderCommand::SetViewport(0, 0, texture->GetWidth(), texture->GetHeight());
        RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });

        // Clear only color and depth buffers for IBL framebuffer
        RenderCommand::ClearColorAndDepth();

        // Render a fullscreen triangle. The old path used CreatePlane(), which
        // lives in the XZ plane and is degenerate in clip-space for this shader;
        // the BRDF LUT stayed black, making fully metallic PBR materials black.
        shader->Bind();
        auto vertexArray = MeshPrimitives::GetFullscreenTriangle();
        vertexArray->Bind();
        HeapBinding::FlushOffsets();
        RenderCommand::DrawIndexed(vertexArray);

        framebuffer->Unbind();

        // Copy from framebuffer color attachment to the output texture
        RenderCommand::CopyImageSubDataFull(
            framebuffer->GetColorAttachmentHandle(0), RendererAPI::TextureTargetType::Texture2D, 0, 0,
            texture->GetRHIHandle(), RendererAPI::TextureTargetType::Texture2D, 0, 0,
            texture->GetWidth(), texture->GetHeight());

        // Restore previous stencil state
        if (wasStencilTestEnabled)
            RenderCommand::EnableStencilTest();
    }

    bool IBLPrecompute::BlendCubemaps(const Ref<TextureCubemap>& from, const Ref<TextureCubemap>& to, f32 factor,
                                      const Ref<TextureCubemap>& target, u32 mipLevels,
                                      ShaderLibrary& shaderLibrary, CubemapBlendTargets& targets)
    {
        OLO_PROFILE_FUNCTION();

        if (!from || !to || !target)
            return false;
        if (from->GetWidth() != target->GetWidth() || to->GetWidth() != target->GetWidth())
        {
            OLO_CORE_ERROR("IBLPrecompute::BlendCubemaps: the sources ({}, {}) and the target ({}) differ in size",
                           from->GetWidth(), to->GetWidth(), target->GetWidth());
            return false;
        }
        if (!shaderLibrary.Exists("CubemapBlend"))
        {
            OLO_CORE_ERROR("IBLPrecompute::BlendCubemaps: CubemapBlend shader not found; the blend target is left as it was");
            return false;
        }
        Ref<Shader> shader = shaderLibrary.Get("CubemapBlend");
        // A program that failed to compile or link is still in the library;
        // binding it selects nothing, and the draws would write garbage.
        shader->EnsureLinked();
        if (!shader->IsReady())
        {
            OLO_CORE_ERROR("IBLPrecompute::BlendCubemaps: the CubemapBlend shader did not link; the blend target is left as it was");
            return false;
        }
        if (!targets.Params)
        {
            targets.Params = UniformBuffer::Create(ShaderBindingLayout::CubemapBlendParamsUBO::GetSize(),
                                                   ShaderBindingLayout::UBO_USER_0, "CubemapBlendParams");
            if (!targets.Params)
                return false;
        }

        HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_ENVIRONMENT, from->GetRHIHandle(),
                                                 RHI::HeapSlotLifetime::Persistent, {}, RHI::NullSamplerKind::Cube);
        HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_USER_0, to->GetRHIHandle(),
                                                 RHI::HeapSlotLifetime::Persistent, {}, RHI::NullSamplerKind::Cube);

        const u32 levels = std::min<u32>(mipLevels, static_cast<u32>(targets.PerMip.size()));
        for (u32 mip = 0; mip < levels; ++mip)
        {
            const u32 size = target->GetWidth() >> mip;
            if (size == 0)
                break;
            Ref<Framebuffer>& framebuffer = targets.PerMip[mip];
            if (!framebuffer || framebuffer->GetSpecification().Width != size)
            {
                FramebufferSpecification fbSpec;
                fbSpec.Width = size;
                fbSpec.Height = size;
                fbSpec.Attachments = CubemapBakeAttachments();
                framebuffer = Framebuffer::Create(fbSpec);
                if (!framebuffer)
                {
                    OLO_CORE_ERROR("IBLPrecompute::BlendCubemaps: failed to allocate the {0}x{0} framebuffer", size);
                    return false;
                }
            }

            shader->Bind();
            ShaderBindingLayout::CubemapBlendParamsUBO params{};
            params.BlendFactor = std::clamp(std::isfinite(factor) ? factor : 0.0f, 0.0f, 1.0f);
            params.BlendLod = static_cast<f32>(mip);
            targets.Params->SetData(&params, ShaderBindingLayout::CubemapBlendParamsUBO::GetSize());
            targets.Params->Bind();
            RenderToCubemap(target, shader, GetCubeMesh(), mip, framebuffer);
        }
        return true;
    }

    const Ref<Mesh>& IBLPrecompute::GetCubeMesh()
    {
        if (!s_CubeMesh)
        {
            s_CubeMesh = MeshPrimitives::CreateSkyboxCube();
        }
        return s_CubeMesh;
    }

    void IBLPrecompute::Shutdown()
    {
        s_CubeMesh.Reset();
        s_IBLCameraUBO.Reset();
    }

    namespace
    {
        // Force a GPU sync so the elapsed-time log lines actually reflect the
        // generator's GPU cost rather than just CPU-side command submission.
        // Both paths funnel through here so the numbers are apples-to-apples.
        f64 MeasureMillisecondsWithGPUSync(auto&& work)
        {
            const auto start = std::chrono::steady_clock::now();
            std::forward<decltype(work)>(work)();
            // Sync — flushes the GL command queue so the elapsed time covers
            // the actual rasterisation work, not just submission.
            RenderCommand::WaitForDeviceIdle();
            const auto end = std::chrono::steady_clock::now();
            return std::chrono::duration<f64, std::milli>(end - start).count();
        }
    } // namespace

    // Enhanced IBL generation methods implementation
    void IBLPrecompute::GenerateIrradianceMapAdvanced(const Ref<TextureCubemap>& environmentMap,
                                                      const Ref<TextureCubemap>& irradianceMap,
                                                      ShaderLibrary& shaderLibrary,
                                                      const IBLConfiguration& config)
    {
        OLO_PROFILE_FUNCTION();
        if (!config.Recurring)
            OLO_CORE_INFO("Generating enhanced irradiance map with {} samples", config.IrradianceSamples);

        if (!shaderLibrary.Exists("IrradianceConvolutionAdvanced"))
        {
            OLO_CORE_ERROR("IBLPrecompute::GenerateIrradianceMapAdvanced: IrradianceConvolutionAdvanced shader not found; "
                           "the irradiance map is left unbaked");
            return;
        }
        const Ref<Shader> shader = shaderLibrary.Get("IrradianceConvolutionAdvanced");

        // The advanced shader reads bright source texels at coarser mips to cut
        // Monte-Carlo noise — refresh the source mip chain so that bias has valid
        // data. A no-op for single-level (e.g. procedural) environment maps.
        environmentMap->GenerateMipmaps();

        // The advanced shader is parameterised through the IBLAdvancedParams UBO
        // (binding 7). The strict Vulkan-SPIR-V pipeline rejects loose default-
        // block uniforms, so the parameters cannot be set via SetInt/SetFloat.
        shader->Bind();
        const auto qualityMultiplier = [&]() -> f32
        {
            switch (config.Quality)
            {
                case IBLQuality::Low:
                    return 0.5f;
                case IBLQuality::Medium:
                    return 1.0f;
                case IBLQuality::High:
                    return 2.0f;
                case IBLQuality::Ultra:
                    return 4.0f;
                default:
                    OLO_CORE_WARN("IBLPrecompute::GenerateIrradianceMapAdvanced: Unhandled IBLQuality value, defaulting to Medium");
                    return 1.0f;
            }
        }();

        ShaderBindingLayout::IBLAdvancedParamsUBO params{};
        params.Roughness = 0.0f; // unused by the irradiance path
        params.QualityMultiplier = qualityMultiplier;
        params.SampleCount = static_cast<i32>(config.IrradianceSamples);
        params.UseImportanceSampling = config.UseImportanceSampling ? 1 : 0;
        params.SourceResolution = static_cast<i32>(environmentMap->GetWidth());

        // Function-scoped: the UBO must outlive the RenderToCubemap draw
        // below. On Vulkan its destructor clears the published binding-state
        // occupant, so a block-scoped UBO left the bake shader reading a NULL
        // device address — a GPU page fault that escalated to
        // VK_ERROR_DEVICE_LOST (#691). GL only tolerated the dangling bind by
        // accident of its object lifetime rules.
        Ref<UniformBuffer> paramsUBO = UniformBuffer::Create(ShaderBindingLayout::IBLAdvancedParamsUBO::GetSize(), ShaderBindingLayout::UBO_USER_0, "IBLAdvancedParams");
        paramsUBO->SetData(&params, ShaderBindingLayout::IBLAdvancedParamsUBO::GetSize());
        paramsUBO->Bind();

        // Bind environment map
        HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_ENVIRONMENT,
                                                 environmentMap->GetRHIHandle(),
                                                 RHI::HeapSlotLifetime::Persistent, {},
                                                 RHI::NullSamplerKind::Cube);

        // A recurring bake (a time-of-day keyframe, #1993) is not timed: the
        // timing waits for the whole GPU queue to drain, a frame hitch paid
        // for a log line, several times a second at a fast clock.
        if (config.Recurring)
        {
            RenderToCubemap(irradianceMap, shader, GetCubeMesh());
            return;
        }
        const f64 elapsedMs = MeasureMillisecondsWithGPUSync([&irradianceMap, &shader]()
                                                             {
            // Single-context, single-pass-per-face bake (see RenderToCubemap).
            RenderToCubemap(irradianceMap, shader, GetCubeMesh()); });

        OLO_CORE_INFO("Enhanced irradiance map generation complete ({:.2f} ms, Monte-Carlo, {} samples)",
                      elapsedMs, config.IrradianceSamples);
    }

    void IBLPrecompute::GeneratePrefilterMapAdvanced(const Ref<TextureCubemap>& environmentMap,
                                                     const Ref<TextureCubemap>& prefilterMap,
                                                     ShaderLibrary& shaderLibrary,
                                                     const IBLConfiguration& config)
    {
        OLO_PROFILE_FUNCTION();
        if (!config.Recurring)
            OLO_CORE_INFO("Generating enhanced prefilter map with {} samples and importance sampling: {}",
                          config.PrefilterSamples, config.UseImportanceSampling);

        // UseImportanceSampling picks between two production shaders; a missing
        // one is an error, never a silent swap to the other.
        const bool usingImportanceShader = config.UseImportanceSampling;
        const std::string shaderName = usingImportanceShader ? "IBLPrefilterImportance" : "IBLPrefilter";
        if (!shaderLibrary.Exists(shaderName))
        {
            OLO_CORE_ERROR("IBLPrecompute::GeneratePrefilterMapAdvanced: {} shader not found; the prefilter map is left unbaked",
                           shaderName);
            return;
        }
        const Ref<Shader> shader = shaderLibrary.Get(shaderName);

        // Each importance sample reads a source mip chosen from its solid angle;
        // refresh the chain so that lookup has valid data (no-op for single-level
        // sources such as the procedural sky cubemap).
        environmentMap->GenerateMipmaps();

        // Bind environment map
        HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_ENVIRONMENT,
                                                 environmentMap->GetRHIHandle(),
                                                 RHI::HeapSlotLifetime::Persistent, {},
                                                 RHI::NullSamplerKind::Cube);

        // IBLPrefilterImportance is driven by IBLAdvancedParams, IBLPrefilter by
        // IBLParametersUBO. Both live at UBO_USER_0 (binding 7) — only one
        // prefilter shader is bound at a time.
        const f32 qualityMultiplier = [&]() -> f32
        {
            switch (config.Quality)
            {
                case IBLQuality::Low:
                    return 0.5f;
                case IBLQuality::Medium:
                    return 1.0f;
                case IBLQuality::High:
                    return 1.5f;
                case IBLQuality::Ultra:
                    return 2.0f;
                default:
                    OLO_CORE_WARN("IBLPrecompute::GeneratePrefilterMapAdvanced: Unhandled IBLQuality value, defaulting to Medium");
                    return 1.0f;
            }
        }();
        const i32 sourceResolution = static_cast<i32>(environmentMap->GetWidth());

        Ref<UniformBuffer> paramsUBO = usingImportanceShader
                                           ? UniformBuffer::Create(ShaderBindingLayout::IBLAdvancedParamsUBO::GetSize(), ShaderBindingLayout::UBO_USER_0, "IBLAdvancedParams")
                                           : UniformBuffer::Create(ShaderBindingLayout::IBLParametersUBO::GetSize(), ShaderBindingLayout::UBO_USER_0, "IBLParameters");

        // Generate each roughness mip with its own sample budget.
        const u32 maxMipLevels = PrefilterMipLevels;
        for (u32 mip = 0; mip < maxMipLevels; ++mip)
        {
            const f32 roughness = static_cast<f32>(mip) / static_cast<f32>(maxMipLevels - 1);

            // Halve the sample budget per mip — higher roughness lobes are
            // smoother and need fewer samples to resolve.
            const u32 sampleCount = std::max(config.PrefilterSamples >> mip, 32u);

            shader->Bind();
            if (usingImportanceShader)
            {
                ShaderBindingLayout::IBLAdvancedParamsUBO params{};
                params.Roughness = roughness;
                params.QualityMultiplier = qualityMultiplier;
                params.SampleCount = static_cast<i32>(sampleCount);
                params.UseImportanceSampling = 1;
                params.SourceResolution = sourceResolution;
                paramsUBO->SetData(&params, ShaderBindingLayout::IBLAdvancedParamsUBO::GetSize());
            }
            else
            {
                // IBLPrefilter.glsl reads only u_Roughness; its sample count is
                // fixed at 1024 in the shader, so sampleCount does not reach it.
                ShaderBindingLayout::IBLParametersUBO params{};
                params.Roughness = roughness;
                params.ExposureAdjustment = 1.0f;
                params.IBLIntensity = 1.0f;
                params.IBLRotation = 0.0f;
                paramsUBO->SetData(&params, ShaderBindingLayout::IBLParametersUBO::GetSize());
            }
            paramsUBO->Bind();

            RenderToCubemap(prefilterMap, shader, GetCubeMesh(), mip);
        }

        if (!config.Recurring)
            OLO_CORE_INFO("Enhanced prefilter map generation complete");
    }

    void IBLPrecompute::GenerateBRDFLutAdvanced(const Ref<Texture2D>& brdfLutMap,
                                                ShaderLibrary& shaderLibrary,
                                                const IBLConfiguration& config)
    {
        OLO_PROFILE_FUNCTION();
        if (!config.Recurring)
            OLO_CORE_INFO("Generating enhanced BRDF LUT");

        if (!shaderLibrary.Exists("BRDFIntegrationAdvanced"))
        {
            OLO_CORE_ERROR("IBLPrecompute::GenerateBRDFLutAdvanced: BRDFIntegrationAdvanced shader not found; "
                           "the BRDF LUT is left unbaked");
            return;
        }
        const Ref<Shader> shader = shaderLibrary.Get("BRDFIntegrationAdvanced");

        shader->Bind();

        // Drive the integrator's sample count through IBLAdvancedParams
        // (binding 7).
        const i32 sampleCount = [&]() -> i32
        {
            switch (config.Quality)
            {
                case IBLQuality::Low:
                    return 256;
                case IBLQuality::Medium:
                    return 512;
                case IBLQuality::High:
                    return 1024;
                case IBLQuality::Ultra:
                    return 2048;
                default:
                    OLO_CORE_WARN("IBLPrecompute::GenerateBRDFLutAdvanced: Unhandled IBLQuality value, defaulting to Medium");
                    return 512;
            }
        }();

        ShaderBindingLayout::IBLAdvancedParamsUBO params{};
        params.Roughness = 0.0f;         // unused by the BRDF path (swept via UV)
        params.QualityMultiplier = 1.0f; // sample count is already final here
        params.SampleCount = sampleCount;
        params.UseImportanceSampling = 1;
        params.SourceResolution = 1; // unused by the BRDF path

        // Function-scoped for the same reason as the irradiance bake above:
        // the UBO must outlive the RenderToTexture draw, or on Vulkan the
        // shader reads a NULL device address and faults the GPU.
        Ref<UniformBuffer> paramsUBO = UniformBuffer::Create(ShaderBindingLayout::IBLAdvancedParamsUBO::GetSize(), ShaderBindingLayout::UBO_USER_0, "IBLAdvancedParams");
        paramsUBO->SetData(&params, ShaderBindingLayout::IBLAdvancedParamsUBO::GetSize());
        paramsUBO->Bind();

        // config.Quality already selected the integrator's sample budget above
        // (256/512/1024/2048). The BRDF LUT is view-independent and cached on
        // disk, and the split-sum integral converges well at these counts, so
        // no extra multi-pass accumulation / higher-precision intermediate is
        // pursued — the straight render is the production path.
        RenderToTexture(brdfLutMap, shader);

        if (!config.Recurring)
            OLO_CORE_INFO("Enhanced BRDF LUT generation complete");
    }

    namespace
    {
        // Convert one row of raw bytes into vec3 pixels based on the cubemap
        // format. The IBL pipeline normalises every loaded HDR to RGBA32F via
        // EnvironmentMap::ConvertEquirectangularToCubemap, so RGBA32F is the
        // expected hot path; the other branches cover hand-authored cubemaps
        // that bypass the HDR conversion (face-list constructors etc.).
        bool DecodeCubemapBytesToVec3(const TArray64<u8>& bytes,
                                      ImageFormat format,
                                      u32 pixelCount,
                                      glm::vec3* outPixels)
        {
            switch (format)
            {
                case ImageFormat::RGBA32F:
                {
                    if (bytes.Num() < pixelCount * 16)
                        return false;
                    // Use memcpy rather than `reinterpret_cast<const f32*>` to
                    // avoid the strict-aliasing UB of reading floats through
                    // an unrelated pointer type — the alignment of the byte
                    // buffer is not guaranteed to match `f32`, and the
                    // standard does not let us punning-read through a
                    // mismatched type.
                    for (u32 i = 0; i < pixelCount; ++i)
                    {
                        f32 rgb[3];
                        std::memcpy(rgb, bytes.GetData() + i * 16, sizeof(rgb));
                        outPixels[i] = glm::vec3(rgb[0], rgb[1], rgb[2]);
                    }
                    return true;
                }
                case ImageFormat::RGB32F:
                {
                    if (bytes.Num() < pixelCount * 12)
                        return false;
                    for (u32 i = 0; i < pixelCount; ++i)
                    {
                        f32 rgb[3];
                        std::memcpy(rgb, bytes.GetData() + i * 12, sizeof(rgb));
                        outPixels[i] = glm::vec3(rgb[0], rgb[1], rgb[2]);
                    }
                    return true;
                }
                case ImageFormat::RGBA8:
                {
                    if (bytes.Num() < pixelCount * 4)
                        return false;
                    constexpr f32 inv255 = 1.0f / 255.0f;
                    for (u32 i = 0; i < pixelCount; ++i)
                    {
                        outPixels[i] = glm::vec3(bytes[i * 4 + 0], bytes[i * 4 + 1], bytes[i * 4 + 2]) * inv255;
                    }
                    return true;
                }
                case ImageFormat::RGB8:
                {
                    if (bytes.Num() < pixelCount * 3)
                        return false;
                    constexpr f32 inv255 = 1.0f / 255.0f;
                    for (u32 i = 0; i < pixelCount; ++i)
                    {
                        outPixels[i] = glm::vec3(bytes[i * 3 + 0], bytes[i * 3 + 1], bytes[i * 3 + 2]) * inv255;
                    }
                    return true;
                }
                default:
                    OLO_CORE_ERROR("DecodeCubemapBytesToVec3: unsupported cubemap format ({})", static_cast<u32>(format));
                    return false;
            }
        }
    } // anonymous namespace

    SHCoefficients IBLPrecompute::ProjectCubemapToSH(const Ref<TextureCubemap>& environmentMap)
    {
        OLO_PROFILE_FUNCTION();

        SHCoefficients zero;
        zero.Zero();

        if (!environmentMap)
        {
            OLO_CORE_ERROR("IBLPrecompute::ProjectCubemapToSH: null environment map");
            return zero;
        }

        const u32 width = environmentMap->GetWidth();
        const u32 height = environmentMap->GetHeight();
        if (width == 0 || width != height)
        {
            OLO_CORE_ERROR("IBLPrecompute::ProjectCubemapToSH: cubemap must be square (got {}x{})", width, height);
            return zero;
        }

        const auto& spec = environmentMap->GetCubemapSpecification();
        const u32 faceTexels = width * height;

        TArray64<glm::vec3> pixels;
        pixels.SetNum(static_cast<sizet>(6) * faceTexels, EAllowShrinking::No);

        TArray64<u8> faceBytes;
        for (u32 face = 0; face < 6; ++face)
        {
            faceBytes.Reset();
            if (!environmentMap->GetFaceData(face, faceBytes, /*mipLevel=*/0))
            {
                OLO_CORE_ERROR("IBLPrecompute::ProjectCubemapToSH: GetFaceData failed for face {}", face);
                return zero;
            }

            glm::vec3* faceDst = pixels.GetData() + static_cast<sizet>(face) * faceTexels;
            if (!DecodeCubemapBytesToVec3(faceBytes, spec.Format, faceTexels, faceDst))
            {
                OLO_CORE_ERROR("IBLPrecompute::ProjectCubemapToSH: byte decode failed for face {}", face);
                return zero;
            }
        }

        return LightProbeBaker::ProjectToSH(std::span<const glm::vec3>(pixels.GetData(), static_cast<sizet>(pixels.Num())), width);
    }

    SHCoefficients IBLPrecompute::GenerateIrradianceMapFromSH(const Ref<TextureCubemap>& environmentMap,
                                                              const Ref<TextureCubemap>& irradianceMap,
                                                              ShaderLibrary& shaderLibrary,
                                                              [[maybe_unused]] const IBLConfiguration& config)
    {
        OLO_PROFILE_FUNCTION();

        SHCoefficients zero;
        zero.Zero();

        if (!environmentMap || !irradianceMap)
        {
            OLO_CORE_ERROR("IBLPrecompute::GenerateIrradianceMapFromSH: null inputs");
            return zero;
        }

        if (!shaderLibrary.Exists("IrradianceFromSH"))
        {
            OLO_CORE_ERROR("IBLPrecompute::GenerateIrradianceMapFromSH: IrradianceFromSH shader not found");
            return zero;
        }

        OLO_CORE_INFO("Generating irradiance map via L2 SH projection (no convolution)");

        const auto pathStart = std::chrono::steady_clock::now();

        // 1. Project the source cubemap onto the L2 SH basis. The result is
        //    radiance SH; we will convert to irradiance SH next.
        SHCoefficients radianceSH = ProjectCubemapToSH(environmentMap);

        // 2. Apply Ramamoorthi-Hanrahan per-band cosine-lobe scaling, divided
        //    by π to match the convention IrradianceConvolutionAdvanced.glsl outputs.
        //    The Ramamoorthi-Hanrahan analytic cosine-lobe constants are
        //    (π, 2π/3, π/4) — those produce the *raw* Lambertian irradiance
        //    integral E(n) = ∫ L(ω) max(N·ω, 0) dω, which for uniform-white
        //    L=1 evaluates to π. But the production convolution shader divides
        //    by π so the stored cubemap reads as 1.0 for uniform-white input
        //    (see `PbrIrradianceAdvancedTest.ImportanceUniformWhiteYieldsUnity`); the
        //    PBR pipeline then does `diffuse = irradiance * albedo` *without*
        //    re-dividing by π. To stay bit-compatible with that convention
        //    every coefficient is divided by π here:
        //       a_0 = 1            (was π)
        //       a_1 = 2/3          (was 2π/3)
        //       a_2 = 1/4          (was π/4)
        //    Output for uniform-white input is now 1.0, identical to the
        //    convolution path. A previous version of this code used the raw
        //    constants and over-brightened SH-mode by π× — visible as a
        //    ~3x exposure bump on every diffuse surface.
        constexpr f32 kCosineLobeA0 = 1.0f;
        constexpr f32 kCosineLobeA1 = 2.0f / 3.0f;
        constexpr f32 kCosineLobeA2 = 1.0f / 4.0f;

        SHCoefficients irradianceSH = radianceSH;
        irradianceSH.Coefficients[0] *= kCosineLobeA0;
        for (u32 i = 1; i <= 3; ++i)
            irradianceSH.Coefficients[i] *= kCosineLobeA1;
        for (u32 i = 4; i <= 8; ++i)
            irradianceSH.Coefficients[i] *= kCosineLobeA2;

        // 3. Upload to the shader's UBO. The GenerateIrradianceMapFromSH path
        //    runs at most once per environment-map regen, so a fresh ad-hoc
        //    UBO (released when the local Ref drops) is fine — no need to
        //    cache it across calls.
        UBOStructures::SHCoefficientsUBO uboData;
        for (u32 i = 0; i < SH_COEFFICIENT_COUNT; ++i)
        {
            uboData.Coefficients[i] = glm::vec4(irradianceSH.Coefficients[i], 0.0f);
        }
        uboData.Coefficients[0].w = 1.0f; // validity flag
        auto shUBO = UniformBuffer::Create(UBOStructures::SHCoefficientsUBO::GetSize(),
                                           ShaderBindingLayout::UBO_SH_COEFFICIENTS);
        shUBO->SetData(&uboData, UBOStructures::SHCoefficientsUBO::GetSize());
        shUBO->Bind();

        // 4. Rasterise the irradiance cubemap with the SH-eval shader. Output
        //    layout matches the convolution path (per-face render -> copy to
        //    cubemap face), so callers consume the result identically.
        auto shader = shaderLibrary.Get("IrradianceFromSH");
        RenderToCubemap(irradianceMap, shader, GetCubeMesh());

        // Sync so the elapsed-time measurement covers GPU work, not just
        // command submission — matches MeasureMillisecondsWithGPUSync above.
        RenderCommand::WaitForDeviceIdle();
        const auto pathEnd = std::chrono::steady_clock::now();
        const f64 elapsedMs = std::chrono::duration<f64, std::milli>(pathEnd - pathStart).count();
        OLO_CORE_INFO("SH-based irradiance map generation complete ({:.2f} ms, L2 SH, 9 coefficients)", elapsedMs);
        return irradianceSH;
    }
} // namespace OloEngine
