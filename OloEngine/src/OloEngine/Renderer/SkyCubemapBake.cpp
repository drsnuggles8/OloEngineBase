#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/SkyCubemapBake.h"
#include "OloEngine/Renderer/CaptureStateGuard.h"

#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/IBLPrecompute.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/TextureCubemap.h"
#include "OloEngine/Renderer/UniformBuffer.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <utility>

namespace OloEngine::SkyBake
{
    namespace
    {
        // The six look directions + 90-degree projection used to capture each
        // cubemap face. Same convention as IBLPrecompute::RenderToCubemap so the
        // baked cubemap is sampled consistently by the rest of the IBL path.
        struct CaptureMatrices
        {
            glm::mat4 Views[6];
            glm::mat4 Projection;
        };

        const CaptureMatrices& GetCaptureMatrices()
        {
            static const CaptureMatrices kMatrices = []
            {
                CaptureMatrices m{};
                m.Views[0] = glm::lookAt(glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f));
                m.Views[1] = glm::lookAt(glm::vec3(0.0f), glm::vec3(-1.0f, 0.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f));
                m.Views[2] = glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f));
                m.Views[3] = glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
                m.Views[4] = glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0.0f, -1.0f, 0.0f));
                m.Views[5] = glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, -1.0f, 0.0f));
                m.Projection = glm::perspective(glm::radians(90.0f), 1.0f, 0.1f, 10.0f);
                return m;
            }();
            return kMatrices;
        }
    } // namespace

    bool RenderSkyToCubemap(Ref<TextureCubemap> cubemap,
                            Ref<Shader> shader,
                            Ref<UniformBuffer> cameraUBO,
                            Ref<UniformBuffer> skyUBO)
    {
        RenderTargets targets;
        return RenderSkyToCubemap(std::move(cubemap), std::move(shader), std::move(cameraUBO), std::move(skyUBO), targets);
    }

    bool RenderSkyToCubemap(Ref<TextureCubemap> cubemap,
                            Ref<Shader> shader,
                            Ref<UniformBuffer> cameraUBO,
                            Ref<UniformBuffer> skyUBO,
                            RenderTargets& targets)
    {
        return RenderSkyFaces(std::move(cubemap), std::move(shader), std::move(cameraUBO), std::move(skyUBO), targets, 0u, 6u, true);
    }

    bool RenderSkyFaces(Ref<TextureCubemap> cubemap,
                        Ref<Shader> shader,
                        Ref<UniformBuffer> cameraUBO,
                        Ref<UniformBuffer> skyUBO,
                        RenderTargets& targets,
                        u32 firstFace, u32 faceCount, bool buildMips)
    {
        OLO_PROFILE_FUNCTION();

        if (!cubemap || !shader || !cameraUBO || !skyUBO)
        {
            OLO_CORE_ERROR("SkyBake::RenderSkyFaces: null argument");
            return false;
        }

        // The bake draws through `cameraUBO` on the frame-published camera
        // binding. The frame's block goes back on every exit, the failed ones
        // included: a pass that reads the camera without binding it (the post
        // passes do) must not find the bake's, which has the same layout and
        // so passes every contract check (issue #1687).
        const CommandDispatch::ScopedFrameCameraRestore restoreFrameCamera;

        const u32 face = cubemap->GetWidth();
        const auto& mats = GetCaptureMatrices();

        const bool wasStencilEnabled = RenderCommand::IsStencilTestEnabled();
        if (wasStencilEnabled)
            RenderCommand::DisableStencilTest();
        // The cube is drawn from the inside under the bake's own culling, depth
        // and blend state, never the caller's (see the guard's header).
        const ScopedFullCoverDrawState drawState;

        shader->Bind();
        skyUBO->Bind();

        if (!targets.FaceTarget || targets.FaceTarget->GetSpecification().Width != face)
        {
            FramebufferSpecification fbSpec;
            fbSpec.Width = face;
            fbSpec.Height = face;
            fbSpec.Attachments = IBLPrecompute::CubemapBakeAttachments();
            targets.FaceTarget = Framebuffer::Create(fbSpec);
        }
        Ref<Framebuffer> framebuffer = targets.FaceTarget;
        if (!framebuffer)
        {
            OLO_CORE_ERROR("SkyBake::RenderSkyFaces: failed to allocate framebuffer");
            if (wasStencilEnabled)
                RenderCommand::EnableStencilTest();
            return false;
        }

        if (!targets.CubeMesh)
            targets.CubeMesh = MeshPrimitives::CreateSkyboxCube();
        Ref<Mesh> cubeMesh = targets.CubeMesh;
        if (!cubeMesh)
        {
            if (wasStencilEnabled)
                RenderCommand::EnableStencilTest();
            return false;
        }

        // Hoisted out of the face loop: the framebuffer is not recreated between
        // faces, so its attachment identity is constant for the whole bake
        // (matches ReflectionProbeBaker::CaptureSceneCubemap).
        const RHI::ResourceHandle fbColor = framebuffer->GetColorAttachmentHandle(0);

        const u32 endFace = std::min(firstFace + faceCount, 6u);
        for (u32 i = std::min(firstFace, 6u); i < endFace; ++i)
        {
            OLO_PROFILE_SCOPE("SkyBake::Face");

            // Update CameraUBO with this face's view/projection. The shader's
            // vertex stage picks up u_ViewProjection just like every other
            // skybox-style shader, turning the cube vertex into a sample dir.
            // A8 seam, CAPTURE flavour (z remap, no y flip) — covers the two
            // procedural sky bakes (Atmosphere/StarNest) that route
            // through this one face loop. These faces are addressed by
            // DIRECTION, not screen uv, so the y flip would only store each
            // face row-mirrored relative to the GL bake while direction->texel
            // addressing stayed API-identical. Dormant today (no sky shader
            // has a pull branch yet) but the correct flavour is free to use
            // now and nothing would fail later if it were wrong.
            ShaderBindingLayout::CameraUBO data;
            data.ViewProjection = RHI::AdjustCaptureProjectionForBackend(mats.Projection * mats.Views[i]);
            data.View = mats.Views[i];
            data.Projection = RHI::AdjustCaptureProjectionForBackend(mats.Projection);
            data.Position = glm::vec3(0.0f);
            data.Pad0 = 0.0f;
            // Reconstruction sibling of the CAPTURE flavour is the RAW matrix
            // (#691): no y flip (capture never flips), no z remap (a
            // reconstructing shader applies its own).
            data.ProjectionForReconstruction = mats.Projection;
            cameraUBO->SetData(&data, ShaderBindingLayout::CameraUBO::GetSize());
            cameraUBO->Bind();

            framebuffer->Bind();
            RenderCommand::SetViewport(0, 0, face, face);
            RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
            RenderCommand::ClearColorAndDepth();

            auto vao = cubeMesh->GetVertexArray();
            vao->Bind();
            RenderCommand::DrawIndexed(vao);

            RenderCommand::CopyImageSubDataFull(
                fbColor, RendererAPI::TextureTargetType::Texture2D, 0, 0,
                cubemap->GetRHIHandle(), RendererAPI::TextureTargetType::TextureCubeMap, 0, static_cast<i32>(i),
                face, face);
        }

        framebuffer->Unbind();

        // Build the mip chain for the freshly baked faces (#943). Every face was
        // written through CopyImageSubDataFull above, which touches level 0 only,
        // so without this the chain is allocated and stale — and a coarse mip of
        // last frame's sky is worse than no mip at all.
        //
        // Why the chain exists: the water surface is a near-mirror that samples
        // this cubemap along `reflect(-viewDir, normal)`. On a rippled sea at a
        // grazing angle that direction sweeps a wide solid angle inside a single
        // pixel, and a single-level cubemap gives the hardware nothing to filter
        // with — the reflection aliases into hard-edged flats (issue #943, and
        // the "plateaus" of #898). Water.glsl now samples it with textureGrad so
        // the footprint picks a mip. Consumers that must keep reading the base
        // level ask for it explicitly (IBLPrefilter.glsl); the skybox draw is
        // unaffected because it samples with no gradient spread.
        //
        // No-op for a cubemap created with GenerateMips = false, so the
        // sky bakes that route through here opt in via their own spec.
        if (buildMips)
            cubemap->GenerateMipmaps();

        if (wasStencilEnabled)
            RenderCommand::EnableStencilTest();

        return true;
    }
} // namespace OloEngine::SkyBake
