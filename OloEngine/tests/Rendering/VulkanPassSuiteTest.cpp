// OLO_TEST_LAYER: plumbing
// =============================================================================
// VulkanPassSuiteTest — #691.6b: REAL render passes through
// the REAL render graph on Vulkan.
//
// This is the end-to-end vehicle. Where VulkanDrawPathTest proves the facade in
// isolation, this fixture runs the graph end-to-end: transient declaration,
// BuildFrameGraph (Setup + planner), Execute through RenderGraphPlanExecutor
// — pass bodies recording through the PROCESS-GLOBAL VulkanRendererAPI (the
// RGCommandContext/RenderCommand statics route there, the injected-vs-global
// trap CommandDispatch documents), planner-emitted barriers lowering through
// IssueBarrierBatch, transients materialising from the VMA pool.
//
// The first tenant is the golden-tested FXAA pass: a producer node draws the
// pilot's hard-edge pattern (via FullscreenBlit.glsl, whose OLO_VULKAN
// pulling branch is this fixture's sibling change), FXAA consumes it through
// its ordinary versioned-input scan, and the output must match the SAME
// golden PNG the original pilot matched — the pilot's proof, re-established
// through the machinery that replaces it.
//
// Device-gated; SKIPs cleanly headless (the VulkanShaderPipelineTest ladder).
// =============================================================================

// Initialize the HAL before gtest can introduce Windows Yield/MemoryBarrier macros.
#include "OloEnginePCH.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/GPUScene/GPUSceneFoliage.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Renderer/Debug/RenderTargetCopyLedger.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"

#include <gtest/gtest.h>

#if !OLO_WITH_VULKAN

TEST(VulkanPassSuite, SkipsWhenNotCompiledIn)
{
    GTEST_SKIP() << "Built with OLO_WITH_VULKAN=OFF — the Vulkan backend is not compiled in.";
}

#else

#include "OloEngine/Particle/GPUParticleSystem.h"
#include "OloEngine/Fluid/GPUFluidSolver.h"
#include "OloEngine/Renderer/GPUScene/GPUScene.h"
#include "OloEngine/Animation/Skeleton.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/RayTracing/DeformedSurfaceCache.h"
#include "OloEngine/Renderer/RayTracing/GroomSurfaceCache.h"
#include "OloEngine/Terrain/Foliage/FoliageGPUCuller.h"
#include "OloEngine/Terrain/Foliage/FoliageInstanceRegistry.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"
#include "OloEngine/Particle/ParticleBatchRenderer.h"
#include "OloEngine/Precipitation/ScreenSpacePrecipitation.h"
#include "OloEngine/Renderer/OITBlendState.h"
#include "OloEngine/Renderer/Camera/Camera.h"
#include "OloEngine/Renderer/DDGI/DDGIProbeUpdatePass.h"
#include "OloEngine/Renderer/Debug/ShaderDebugDraw.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/Debug/ShaderDebugDrawTypes.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/Vertex.h"
#include "OloEngine/Renderer/Passes/ShadowRenderPass.h"
#include "OloEngine/Renderer/Shadow/VirtualShadowMap.h"
#include "OloEngine/Task/NamedThreads.h"
#include "OloEngine/Task/Scheduler.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualMeshGpuData.h"
#include "VirtualRasterCoverageMirror.h"
#include "../Groom/GroomBindingFixture.h"
#include "../Groom/GroomExpandGuidesFixture.h"
#include "../Groom/GroomStrandFixture.h"
#include "OloEngine/Groom/GroomBindingBuilder.h"
#include "ScopedRendererApi.h"
#include "VulkanTestSupport.h"
#include "PropertyTests/PerfBaselineGate.h"
#include "../TestOptions.h"
#include "OloEngine/Renderer/Passes/AOApplyRenderPass.h"
#include "OloEngine/Renderer/Passes/BloomRenderPass.h"
#include "OloEngine/Renderer/Passes/ChromaticAberrationRenderPass.h"
#include "OloEngine/Renderer/Passes/CloudscapeRenderPass.h"
#include "OloEngine/Renderer/Passes/ColorGradingRenderPass.h"
#include "OloEngine/Renderer/Passes/ContactShadowRenderPass.h"
#include "OloEngine/Renderer/Passes/DOFRenderPass.h"
#include "OloEngine/Renderer/Passes/DepthVelocityUpscalePass.h"
#include "OloEngine/Renderer/Passes/EASURenderPass.h"
#include "OloEngine/Renderer/Passes/FXAARenderPass.h"
#include "OloEngine/Renderer/Passes/FinalRenderPass.h"
#include "OloEngine/Renderer/Passes/FluidIntermediatesPass.h"
#include "OloEngine/Renderer/Passes/FogRenderPass.h"
#include "OloEngine/Renderer/Passes/GTAORenderPass.h"
#include "OloEngine/Renderer/Passes/GroomRenderPass.h"
#include "OloEngine/Renderer/GBuffer.h"
#include "OloEngine/Renderer/Buffer.h"
#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/LightmapPageEncoding.h"
#include "OloEngine/Renderer/VertexArray.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/Commands/CommandPacket.h"
#include "OloEngine/Renderer/Commands/FrameDataBuffer.h"
#include "OloEngine/Renderer/Commands/DrawKey.h"
#include "OloEngine/Renderer/Commands/RenderCommand.h"
#include "OloEngine/Renderer/Occlusion/OcclusionQueryPool.h"
#include "OloEngine/Renderer/Passes/DecalRenderPass.h"
#include "OloEngine/Renderer/Passes/DeferredOpaqueDecalPass.h"
#include "OloEngine/Renderer/Passes/DeferredLightingPass.h"
#include "OloEngine/Renderer/Passes/FluidCompositePass.h"
#include "OloEngine/Renderer/Passes/ForwardOverlayRenderPass.h"
#include "OloEngine/Renderer/Passes/MotionBlurRenderPass.h"
#include "OloEngine/Renderer/Passes/ParticleRenderPass.h"
#include "OloEngine/Renderer/Passes/ShaderDebugDrawPass.h"
#include "OloEngine/Renderer/Passes/OITPrepareRenderPass.h"
#include "OloEngine/Renderer/Passes/OITResolveRenderPass.h"
#include "OloEngine/Renderer/Passes/OverdrawRenderPass.h"
#include "OloEngine/Renderer/Passes/SceneRenderPass.h"
#include "OloEngine/Renderer/Passes/PrecipitationRenderPass.h"
#include "OloEngine/Renderer/Passes/SSAORenderPass.h"
#include "OloEngine/Renderer/Passes/SSGIRenderPass.h"
#include "OloEngine/Renderer/Passes/SSRRenderPass.h"
#include "OloEngine/Renderer/Passes/SSSRenderPass.h"
#include "OloEngine/Renderer/Passes/SceneAttachmentSnapshotPass.h"
#include "OloEngine/Renderer/Passes/SelectionOutlineRenderPass.h"
#include "OloEngine/Renderer/Passes/TAARenderPass.h"
#include "OloEngine/Renderer/Passes/ToneMapRenderPass.h"
#include "OloEngine/Renderer/DisplayOutput.h"
#include "OloEngine/Renderer/Passes/UICompositeRenderPass.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/UI/UIShapes.h"
#include "OloEngine/Renderer/Passes/VignetteRenderPass.h"
#include "OloEngine/Renderer/Passes/VolumetricFogPass.h"
#include "OloEngine/Renderer/Texture3D.h"
#include <glm/gtc/packing.hpp>
#include "Platform/Vulkan/VulkanImageInfoRegistry.h"
#include "OloEngine/Renderer/PlanarReflection.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/RGCommandContext.h"
#include "OloEngine/Renderer/RHI/RHIResourceRegistry.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/RenderGraph.h"
#include "OloEngine/Renderer/RenderGraphNode.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Renderer3DDrawHelpers.h"
#include "OloEngine/Renderer/RendererAPI.h"
#include "OloEngine/Renderer/ResourceHandle.h" // ResourceNames::*
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Renderer/Texture2DArray.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "Platform/Vulkan/VulkanBindingState.h"
#include "Platform/Vulkan/VulkanBufferResources.h"
#include "Platform/Vulkan/VulkanCapabilities.h"
#include "Platform/Vulkan/VulkanDescriptorHeapBackend.h"
#include "Platform/Vulkan/VulkanOneShot.h"
#include "Platform/Vulkan/VulkanStorageBuffer.h"
#include "Platform/Vulkan/VulkanDevice.h"
#include "Platform/Vulkan/VulkanFrameArena.h"
#include "Platform/Vulkan/VulkanPipelineBuilder.h"
#include "Platform/Vulkan/VulkanPipelineCache.h"
#include "Platform/Vulkan/VulkanRendererAPI.h"
#include "Platform/Vulkan/VulkanResourceHeap.h"
#include "Platform/Vulkan/VulkanSamplerHeap.h"
#include "Platform/Vulkan/VulkanShader.h"
#include "Platform/Vulkan/VulkanTransientResources.h"

#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/glm.hpp>
#include <stb_image/stb_image.h>
#include <stb_image/stb_image_write.h>
#include <volk.h>
// After volk (GLFW only declares its Vulkan entry points when VK types are
// visible); used solely for the glfwGetCurrentContext teardown guard.
#include <GLFW/glfw3.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <string>
#include <chrono>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace
{
    using namespace OloEngine;

    // Restores the API it found, which is Vulkan in the --olo-rhi=vulkan process
    // (ScopedRendererApi.h, #1693).
    using OloEngine::Tests::ScopedVulkanApiSelection;

    // Walk up from the test binary's cwd until OloEditor/ is found, then
    // enter it — shader paths are relative to it (the pilot fixture's rule).
    bool ChangeToOloEditorDir()
    {
        namespace fs = std::filesystem;
        fs::path current = fs::current_path();
        for (int i = 0; i < 6; ++i)
        {
            if (fs::exists(current / "OloEditor" / "assets" / "shaders"))
            {
                fs::current_path(current / "OloEditor");
                return true;
            }
            if (fs::exists(current / "assets" / "shaders") &&
                current.filename() == "OloEditor")
            {
                return true;
            }
            if (!current.has_parent_path() || current.parent_path() == current)
            {
                break;
            }
            current = current.parent_path();
        }
        return false;
    }

    // Solid-colour input for analytic-contract tenants (a vignette's
    // darkening, a chromatic aberration's channel split, … are all cleanest
    // to assert against a uniform field).
    Ref<Texture2D> MakeSolidTexture(u32 size, u8 r, u8 g, u8 b, u8 a)
    {
        TArray64<u8> pixels(static_cast<sizet>(size) * size * 4);
        for (sizet i = 0; i < pixels.Num(); i += 4)
        {
            pixels[i + 0] = r;
            pixels[i + 1] = g;
            pixels[i + 2] = b;
            pixels[i + 3] = a;
        }
        TextureSpecification spec;
        spec.Width = size;
        spec.Height = size;
        spec.Format = ImageFormat::RGBA8;
        spec.GenerateMips = false;
        auto texture = Texture2D::Create(spec);
        if (texture)
            texture->SetData(pixels.GetData(), static_cast<u32>(pixels.Num()));
        return texture;
    }

    // A clean vertical black|white edge at pixel column `edgeX` — for
    // contracts that need a step response away from the screen centre (a
    // radial effect like chromatic aberration is zero AT the centre).
    Ref<Texture2D> MakeVerticalEdgeTexture(u32 size, u32 edgeX)
    {
        TArray64<u8> pixels(static_cast<sizet>(size) * size * 4);
        for (u32 y = 0; y < size; ++y)
        {
            for (u32 x = 0; x < size; ++x)
            {
                const u8 v = x >= edgeX ? 255 : 0;
                const sizet i = (static_cast<sizet>(y) * size + x) * 4;
                pixels[i + 0] = v;
                pixels[i + 1] = v;
                pixels[i + 2] = v;
                pixels[i + 3] = 255;
            }
        }
        TextureSpecification spec;
        spec.Width = size;
        spec.Height = size;
        spec.Format = ImageFormat::RGBA8;
        spec.GenerateMips = false;
        auto texture = Texture2D::Create(spec);
        if (texture)
            texture->SetData(pixels.GetData(), static_cast<u32>(pixels.Num()));
        return texture;
    }

    // Two horizontal bands split at buffer row `splitY`: rows < splitY get
    // `low`, rows >= splitY get `high`. Buffer row r samples at v=(r+0.5)/size
    // — the harness is row-identity end to end (the FXAA golden pins it), so
    // band membership is plain row math. Used as depth / radiance stand-ins
    // for the screen-space marchers (a nearer wall in the upper band).
    Ref<Texture2D> MakeHorizontalSplitTexture(u32 size, u32 splitY,
                                              const std::array<u8, 4>& low,
                                              const std::array<u8, 4>& high)
    {
        TArray64<u8> pixels(static_cast<sizet>(size) * size * 4);
        for (u32 y = 0; y < size; ++y)
        {
            const auto& rgba = y < splitY ? low : high;
            for (u32 x = 0; x < size; ++x)
            {
                const sizet i = (static_cast<sizet>(y) * size + x) * 4;
                pixels[i + 0] = rgba[0];
                pixels[i + 1] = rgba[1];
                pixels[i + 2] = rgba[2];
                pixels[i + 3] = rgba[3];
            }
        }
        TextureSpecification spec;
        spec.Width = size;
        spec.Height = size;
        spec.Format = ImageFormat::RGBA8;
        spec.GenerateMips = false;
        auto texture = Texture2D::Create(spec);
        if (texture)
            texture->SetData(pixels.GetData(), static_cast<u32>(pixels.Num()));
        return texture;
    }

    // The pilot's golden input (VulkanShaderPipelineTest::MakeHardEdgePattern,
    // replicated byte-for-byte — same input, same golden).
    std::vector<f32> MakeHardEdgePattern(u32 size)
    {
        std::vector<f32> pixels(static_cast<sizet>(size) * size * 4);
        for (u32 y = 0; y < size; ++y)
        {
            for (u32 x = 0; x < size; ++x)
            {
                const f32 v = (x + (y % 8)) < (size / 2 + ((y / 8) % 2) * 4) ? 0.0f : 1.0f;
                const sizet i = (static_cast<sizet>(y) * size + x) * 4;
                pixels[i + 0] = v;
                pixels[i + 1] = v;
                pixels[i + 2] = v;
                pixels[i + 3] = 1.0f;
            }
        }
        return pixels;
    }

    // IEEE 754 binary16 -> f32 for RGBA16F volume readbacks (the froxel fog
    // tenant reads the integrated volume back raw; no engine 3D readback
    // exists and none is added for a test).
    f32 HalfToFloat(u16 h)
    {
        const u32 sign = (static_cast<u32>(h) >> 15) & 0x1u;
        const u32 exponent = (static_cast<u32>(h) >> 10) & 0x1Fu;
        const u32 mantissa = static_cast<u32>(h) & 0x3FFu;
        u32 bits;
        if (exponent == 0u)
        {
            if (mantissa == 0u)
            {
                bits = sign << 31;
            }
            else
            {
                // Subnormal: normalise into f32.
                u32 e = 0;
                u32 m = mantissa;
                while ((m & 0x400u) == 0u)
                {
                    m <<= 1u;
                    ++e;
                }
                bits = (sign << 31) | ((127u - 15u - e + 1u) << 23) | ((m & 0x3FFu) << 13);
            }
        }
        else if (exponent == 0x1Fu)
        {
            bits = (sign << 31) | 0x7F800000u | (mantissa << 13); // inf / NaN
        }
        else
        {
            bits = (sign << 31) | ((exponent - 15u + 127u) << 23) | (mantissa << 13);
        }
        return std::bit_cast<f32>(bits);
    }

    // A producer that draws a preloaded texture into the canonical
    // post-chain input as a NEW VERSION — the shape every upstream pass
    // uses, so FXAA's ordinary versioned-input scan finds it.
    class PatternProducerPass : public RenderGraphNode
    {
      public:
        // The producer's target defaults to the post-chain input; tenants
        // whose candidate ladder ends elsewhere (EASU reads the SceneColor
        // family) redirect it via the slot accessor + names.
        using TargetSlotAccessor = std::function<RGFramebufferHandle&(FrameBlackboard&)>;

        PatternProducerPass(Ref<Texture2D> pattern, Ref<Shader> blitShader, std::string targetResource = std::string(ResourceNames::PostProcessColor), std::string targetTextureView = std::string(ResourceNames::PostProcessColorTexture), TargetSlotAccessor targetSlot = [](FrameBlackboard& blackboard) -> RGFramebufferHandle&
                            { return blackboard.Post.PostProcessColor; })
            : m_Pattern(std::move(pattern)), m_BlitShader(std::move(blitShader)), m_TargetResource(std::move(targetResource)), m_TargetTextureView(std::move(targetTextureView)), m_TargetSlot(std::move(targetSlot))
        {
            SetName("TestPatternProducer");
        }

        void Init(const FramebufferSpecification& /*spec*/) override
        {
        }

        void Setup(RGBuilder& builder, FrameBlackboard& blackboard) override
        {
            RenderGraphNode::Setup(builder, blackboard);
            auto& slot = m_TargetSlot(blackboard);
            if (!slot.IsValid())
            {
                return;
            }
            constexpr std::string_view versionTag = "TestPatternProducer";
            const auto output = builder.WriteNewVersion(slot, RGWriteUsage::RenderTarget, versionTag);
            SetPrimaryOutputFramebufferHandle(output);
            SetPrimaryOutputTextureHandle(builder.CreateFramebufferAttachmentView(
                m_TargetTextureView + "@" + std::string(versionTag), output, 0u));
        }

        void Execute(RGCommandContext& context) override
        {
            auto framebuffer = context.ResolveFramebuffer(GetPrimaryOutputFramebufferHandle());
            if (!framebuffer || !m_BlitShader || !m_Pattern)
            {
                return;
            }
            framebuffer->Bind();
            const auto& spec = framebuffer->GetSpecification();
            context.SetViewport(0, 0, spec.Width, spec.Height);
            if (ClearTargetFirst)
            {
                // Folds into the scope's loadOp on Vulkan: color -> clear
                // color, depth -> 1.0 (the far plane the depth-seed chain's
                // fallback contract needs to displace).
                context.SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
                context.Clear();
            }
            if (WriteDepth)
            {
                // Author depth: the raw-NDC triangle sits at z = 0, which
                // rasterises to depth 0.0 on Vulkan (no [-1,1] remap for
                // pass-through vertices) — Always so the clear value never
                // gates the write.
                context.SetDepthTest(true);
                context.SetDepthMask(true);
                RenderCommand::SetDepthFunc(RHI::CompareOp::Always);
            }
            else
            {
                context.SetDepthTest(false);
                context.SetDepthMask(false);
            }
            context.SetBlendState(false);
            context.SetCulling(false);

            m_BlitShader->Bind();
            // External preloaded content — bound directly (upload seeded its
            // layout), the material-texture shape.
            RenderCommand::BindTexture(0, m_Pattern->GetRHIHandle());

            const auto va = MeshPrimitives::GetFullscreenTriangle();
            context.DrawIndexed(va);
            if (WriteDepth)
            {
                // Leave the recorded state at the fixture default.
                RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
                context.SetDepthMask(false);
                context.SetDepthTest(false);
            }
            framebuffer->Unbind();
            DidDraw = true;
        }

        [[nodiscard]] Ref<Framebuffer> GetTarget() const override
        {
            return nullptr;
        }

        // The reachability cull walks DECLARED read edges backward from the
        // final pass. A tenant whose pass consumes the produced content
        // through an ATTACHMENT VIEW of the framebuffer (OITPrepare's depth
        // read) — or through no declared edge at all — leaves the producer
        // unreachable and culled. Marking it side-effecting keeps it, which
        // matches what it is: an authored-content source, not derived work.
        [[nodiscard]] bool IsSideEffecting() const override
        {
            return TreatAsSideEffecting;
        }

        // Diagnosis seam: false after Execute means the resolve guard
        // early-returned and nothing recorded.
        bool DidDraw = false;
        // Opt-in (see IsSideEffecting): defaults off so the versioned-input
        // tenants keep exercising the real reachability chain.
        bool TreatAsSideEffecting = false;
        // OITPrepare's depth-seed chain (#691): clear the target
        // (color + depth -> 1.0) at scope open, then author depth from the
        // raw-NDC triangle (z = 0 -> Vulkan depth 0.0).
        bool ClearTargetFirst = false;
        bool WriteDepth = false;

        [[nodiscard]] const std::string& GetTargetResource() const
        {
            return m_TargetResource;
        }
        [[nodiscard]] const TargetSlotAccessor& GetTargetSlot() const
        {
            return m_TargetSlot;
        }

      private:
        Ref<Texture2D> m_Pattern;
        Ref<Shader> m_BlitShader;
        std::string m_TargetResource;
        std::string m_TargetTextureView;
        TargetSlotAccessor m_TargetSlot;
    };
} // namespace

class VulkanPassSuite : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        // The one gate (VulkanTestSupport.h). It replaces the inline probe
        // ladder this fixture used to carry — which is how the fixture came to
        // be the last Vulkan suite not honouring `--olo-gl-backend=none`
        // (#1107) — and additionally reports into the end-of-run coverage
        // banner, so 58 silent skips can no longer read as 58 passes (#1300).
        OLO_VULKAN_DEVICE_OR_SKIP();

        if (!ChangeToOloEditorDir())
            GTEST_SKIP() << "OloEditor/ not found from the test cwd — shader paths unavailable.";

        m_Device = std::make_unique<VulkanDevice>();
        try
        {
            m_Device->Init([](VkInstance)
                           { return VK_NULL_HANDLE; });
        }
        catch (const std::exception& e)
        {
            m_Device.reset();
            GTEST_SKIP() << "Vulkan bring-up refused on a contract-satisfying machine: " << e.what();
        }

        VulkanDevice::ResetValidationErrorCount();

        // Tenants drive passes without a scene, so nothing overwrites the frame
        // camera the last rendered scene left in Renderer3D; an earlier GL test's
        // render origin would shift every origin-relative upload (#1484).
        Renderer3D::ResetFrameCamera();
        // The same for what the last rendered scene published (ADR 0025).
        Renderer3D::ResetSceneState();

        // The graph's pass bodies route through the RenderCommand statics —
        // the PROCESS-GLOBAL backend must be the Vulkan one for the duration.
        // Selection stays active for the whole test (factories switch on it
        // at call time); TearDown restores both.
        m_PreviousDescriptorHeapEnabled = RHI::DescriptorHeap::Get().IsEnabled();
        m_HadOpenGlContext = glfwGetCurrentContext() != nullptr;
        if (m_HadOpenGlContext)
            RenderCommand::ShutdownGpuResources();
        m_Selection.emplace();
        RenderCommand::RecreateForSelectedBackend();

        VkCommandBufferAllocateInfo allocInfo{};
        allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocInfo.commandPool = m_Device->GetCommandPool();
        allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocInfo.commandBufferCount = 1;
        ASSERT_EQ(vkAllocateCommandBuffers(m_Device->GetDevice(), &allocInfo, &m_Cmd), VK_SUCCESS);

        VkFenceCreateInfo fenceInfo{};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        ASSERT_EQ(vkCreateFence(m_Device->GetDevice(), &fenceInfo, nullptr, &m_Fence), VK_SUCCESS);
    }

    void TearDown() override
    {
        if (!m_Device)
            return;
        vkDeviceWaitIdle(m_Device->GetDevice());
        // Failure-path net: a tenant that re-homed the
        // ShaderDebugDraw / particle-batch statics onto this device normally
        // shuts them down itself, but an ASSERT exit skips that — and a
        // Vulkan-currency static surviving past device teardown asserts in
        // the allocator (the MeshPrimitives lesson). Scope: when this test
        // flagged a re-home, or when no production GL renderer exists (an
        // isolated run — the statics can only be this suite's). NEVER
        // unconditionally mid-suite: that would strip the GL renderer's
        // live statics from tests that never touched them.
        if (m_ReinitShaderDebugDrawOnTearDown || !Renderer3D::IsInitialized())
        {
            if (ShaderDebugDraw::IsInitialised())
                ShaderDebugDraw::Shutdown();
        }
        if (m_ReinitParticleBatchRendererOnTearDown || !Renderer3D::IsInitialized())
        {
            ParticleBatchRenderer::Shutdown(); // safe on empty statics
        }
        // Pass setup can lazily allocate inert VSM sampling buffers without
        // Renderer3D::Init, on the backend that binds them (#1655). The Vulkan
        // set is this suite's whether or not a GL renderer is up, and goes
        // before FlushAll below; a live GL renderer's own set stays. In a
        // standalone Vulkan run the whole VSM is this device's.
        Renderer3D::GetShadowMap().GetVirtualShadowMap().ReleaseInertSamplingBindings(RendererAPI::API::Vulkan);
        if (!Renderer3D::HasInitialized())
            Renderer3D::GetShadowMap().GetVirtualShadowMap().Shutdown();
        // The fullscreen-triangle cache is a process STATIC now holding
        // Vulkan VMA buffers (this fixture is the first to route the real
        // MeshPrimitives triangle through the backend) — released here or
        // the allocator teardown asserts on the leak.
        MeshPrimitives::Shutdown();
        VulkanPipelineBuilder::Get().ReleaseAll();
        VulkanPipelineCache::Get().SaveAndDestroy();
        VulkanFrameArena::Get().ReleaseBuffers();
        // A tenant that installed the Vulkan descriptor backend must retire it
        // while its device and resource heap are still alive. SetUp retired the
        // displaced GL heap before replacing its owning RenderCommand instance;
        // the ordinary fixture restore below creates a fresh GL backend.
        if (m_ShutdownDescriptorHeapOnTearDown)
            RHI::DescriptorHeap::Get().Shutdown();
        VulkanResourceHeap::Get().Release();
        // #691: raw facade resources (CreateTexture2DHandle /
        // CreateFramebufferHandle) are OWNED by process-wide side registries.
        // Tenants normally retire them through DeleteTexture/DeleteFramebuffer
        // in their pass destructors, but an ASSERT exit skips that — and a
        // registry entry surviving past device teardown is a leaked VMA image
        // the allocator asserts on. Release BEFORE FlushAll so the dropped
        // Refs' reclaim entries are destroyed on the still-live device.
        VulkanRawTextureRegistry::Get().ReleaseAll();
        VulkanRawFramebufferRegistry::Get().ReleaseAll();
        VulkanDeferredReclaim::Get().FlushAll();
        if (m_Fence != VK_NULL_HANDLE)
            vkDestroyFence(m_Device->GetDevice(), m_Fence, nullptr);
        m_Device->Shutdown();
        // AFTER Shutdown, deliberately: vkDestroyDevice is when the object
        // tracker reports leaked handles, and the next SetUp resets the
        // counter — so reading it before teardown could never see the very
        // leak reports several tenants say they rely on (the occlusion-query
        // pool retirement note, for one).
        EXPECT_EQ(VulkanDevice::GetValidationErrorCount(), 0u)
            << "Zero validation errors (sync validation included in debug builds; "
               "device-teardown object-leak reports land here too)";
        m_Device.reset();

        // Restore the process-global backend to the one the test found (the
        // OpenGL process's, since the gate keeps this fixture out of the
        // --olo-rhi=vulkan one): selection back first, then recreate against
        // it — the amendment (34) fixture discipline.
        m_Selection.reset();
        RenderCommand::RecreateForSelectedBackend();
        // The recreated GL object is a FRESH instance whose caps were never
        // queried — without Init() its GL_MAX_DRAW_BUFFERS reads 0 and every
        // SetDrawBuffers/SetBlendStateForAttachment downstream clamps to
        // NOTHING (82 later suite tests failed exactly this way: this fixture
        // is the first to swap the PROCESS-GLOBAL api object rather than
        // inject a local one, so it is the first to need the re-init half of
        // the restore). Guarded on a live GL context: with none current the
        // caps queries would touch GL functions illegally, and no GL test can
        // run in that environment anyway.
        if (m_HadOpenGlContext)
        {
            RenderCommand::Init();
            RHI::DescriptorHeap::Get().SetEnabled(m_PreviousDescriptorHeapEnabled);
            // Tenants that re-home process-wide renderer
            // statics onto the Vulkan device (the ShaderDebugDraw channels,
            // the particle batch renderer) tear the GL-currency versions down
            // first and release their Vulkan versions before device teardown.
            // When the production GL renderer is still up (mid-suite runs —
            // Renderer3D::IsInitialized() survives across fixtures), re-init
            // them on the restored GL backend, or every later GL test that
            // relies on Renderer3D::Init's statics finds them missing (the
            // amendment (34) contamination class; ShaderDebugDrawVisualTest
            // and the particle visual tests run AFTER this suite).
            if (m_ReinitShaderDebugDrawOnTearDown && Renderer3D::IsInitialized())
                ShaderDebugDraw::Init();
            if (m_ReinitParticleBatchRendererOnTearDown && Renderer3D::IsInitialized())
                ParticleBatchRenderer::Init();
        }
        m_ReinitShaderDebugDrawOnTearDown = false;
        m_ReinitParticleBatchRendererOnTearDown = false;
        m_ShutdownDescriptorHeapOnTearDown = false;
        m_HadOpenGlContext = false;
    }

    // The tenant harness: producer(input) -> passNode -> caller-backed
    // output, through the real graph on the process-global Vulkan backend.
    // Asserts the shared execute contracts (every draw prepared, none
    // dropped, zero resolve failures, the pass's GetTarget() non-null) and
    // returns the output readback for the tenant's own pixel assertions.
    // The FXAA test predates this helper and keeps its deeper diagnostics
    // (plan dump, intermediate bisect, golden compare) inline.
    //
    // `expectedDraws` counts the producer's one draw plus the tenant's own. It
    // is 2 for the single-draw majority; a pass that renders a signal, resolves
    // it temporally and composites it inside one Execute (SSR and SSGI since
    // issue #902) is 4. The number is asserted rather than ignored on purpose —
    // a silently dropped draw is exactly what this harness exists to catch.
    TArray64<u8> RunSinglePassChain(u32 size,
                                    const Ref<PatternProducerPass>& producer,
                                    const Ref<RenderGraphNode>& passNode,
                                    const char* finalPassName,
                                    std::string_view outputResourceName,
                                    const std::function<void(FrameBlackboard&, RGFramebufferHandle)>& assignOutput,
                                    u32 expectedDraws = 2u,
                                    u32 outputAttachments = 1u)
    {
        TArray64<u8> rendered;

        RenderGraph graph;
        // Pool materialization is opt-in; production enables it in
        // Renderer3DRenderGraphSetup (the fixture-contract list in this
        // file's header).
        graph.SetTransientMaterializationEnabled(true);

        RGResourceDesc fbDesc;
        fbDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        fbDesc.Format = RGResourceFormat::RGBA8UNorm;
        fbDesc.Width = size;
        fbDesc.Height = size;

        auto& blackboard = graph.GetBlackboard();
        producer->GetTargetSlot()(blackboard) =
            graph.DeclareTransientFramebuffer(producer->GetTargetResource(), fbDesc);

        // Auxiliary inputs (depth, G-buffer planes, …): tenants import
        // uploaded stand-in textures under the blackboard names their pass's
        // Setup reads.
        if (m_ExtraSetup)
            m_ExtraSetup(graph, blackboard);

        // The output as the pass's production declaration has it: TAA's has a
        // second attachment, the resolve its history keeps (#1533).
        FramebufferSpecification outputSpec;
        outputSpec.Width = size;
        outputSpec.Height = size;
        RGResourceDesc outputDesc = fbDesc;
        for (u32 a = 0; a < outputAttachments; ++a)
        {
            outputSpec.Attachments.Attachments.Add(FramebufferTextureSpecification(FramebufferTextureFormat::RGBA8));
            if (outputAttachments > 1u)
                outputDesc.Attachments.Add(RGResourceFormat::RGBA8UNorm);
        }
        Ref<Framebuffer> outputFramebuffer = Framebuffer::Create(outputSpec);
        if (!outputFramebuffer)
        {
            ADD_FAILURE() << "backed output framebuffer creation failed";
            return rendered;
        }
        assignOutput(blackboard, graph.DeclareTransientFramebuffer(outputResourceName, outputDesc, outputFramebuffer));

        graph.AddNode(producer);
        graph.AddNode(passNode);
        graph.SetFinalPass(finalPassName);
        graph.BuildFrameGraph();

        // ADR amendment (57) lists zero-stub among the instruments every wave
        // fixture carries, but this shared harness was omitting it — so nine
        // tenants could have had a facade entry point fall through to
        // UnimplementedStub while still producing their pixels by other means. A
        // DELTA, not an absolute: the counter is cumulative across a fixture's
        // tenants (and historically the SSAO stub-floor tenant deliberately
        // accumulated hits before its promotion).
        const u32 stubsBefore =
            static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI()).GetUnimplementedStubHitCount();

        SubmitFrame(
            [&]()
            {
                graph.Execute();
                if (m_AfterExecute)
                    m_AfterExecute();

                auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
                RHI::Barrier toSampled{};
                toSampled.Resource = outputFramebuffer->GetColorAttachmentHandle(0);
                toSampled.Before = m_OutputBarrierBefore;
                toSampled.After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
            });

        EXPECT_TRUE(producer->DidDraw) << finalPassName << ": the producer pass early-returned";
        EXPECT_TRUE(passNode->GetTarget()) << finalPassName << ": the pass early-returned (input/output/shader guard)";
        for (const auto& failure : graph.GetResolveFailures())
        {
            ADD_FAILURE() << finalPassName << ": resolve failure pass='" << failure.PassName.ToView() << "' reason='"
                          << failure.Reason.ToView() << "' x" << failure.Count;
        }
        {
            auto& vkApi = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
            EXPECT_EQ(vkApi.GetPreparedDrawsThisRecording(), expectedDraws)
                << finalPassName << ": expected exactly " << expectedDraws << " draws";
            EXPECT_EQ(vkApi.GetDroppedDrawsThisRecording(), 0u) << finalPassName << ": a draw dropped silently";
            EXPECT_EQ(vkApi.GetUnimplementedStubHitCount(), stubsBefore)
                << finalPassName << ": the chain fell through to an unimplemented stub";
        }

        auto* vkOutput = static_cast<VulkanFramebuffer*>(outputFramebuffer.Raw());
        if (vkOutput->GetColorAttachmentImage(0) == nullptr ||
            !vkOutput->GetColorAttachmentImage(0)->GetData(rendered, 0))
        {
            ADD_FAILURE() << finalPassName << ": output readback failed";
        }
        return rendered;
    }

    // One simulated frame through the GLOBAL backend's recording bracket.
    void SubmitFrame(const std::function<void()>& work, const std::function<void()>& beforeFenceWait = {})
    {
        auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
        ASSERT_EQ(vkResetCommandBuffer(m_Cmd, 0), VK_SUCCESS);
        VkCommandBufferBeginInfo beginInfo{};
        beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        ASSERT_EQ(vkBeginCommandBuffer(m_Cmd, &beginInfo), VK_SUCCESS);

        auto queryCompletion = api.BeginRecording(m_Cmd);
        work();
        api.EndRecording();

        ASSERT_EQ(vkEndCommandBuffer(m_Cmd), VK_SUCCESS);

        ASSERT_EQ(vkResetFences(m_Device->GetDevice(), 1, &m_Fence), VK_SUCCESS);
        ASSERT_EQ(OloEngine::Tests::SubmitWithStagedFenceOps(m_Device->GetQueue(), m_Cmd, m_Fence), VK_SUCCESS);
        queryCompletion->SubmittedFence = m_Fence;
        if (beforeFenceWait)
        {
            beforeFenceWait();
        }
        ASSERT_EQ(vkWaitForFences(m_Device->GetDevice(), 1, &m_Fence, VK_TRUE, UINT64_MAX), VK_SUCCESS);
        queryCompletion->Completed = true;
        VulkanDeferredReclaim::Get().NotifyFrameCompleted();
    }

    struct alignas(16) TestLightmapRegions
    {
        glm::vec4 First;
        glm::vec4 Second;
        glm::vec4 Third;
    };
    static_assert(sizeof(TestLightmapRegions) == 48);

    struct LightmapSampleHarness
    {
        Ref<UniformBuffer> LightmapUbo;
        Ref<UniformBuffer> RegionUbo;
        Ref<Shader> ShaderProgram;
        Ref<Framebuffer> Output;
    };

    LightmapSampleHarness CreateLightmapSampleHarness(u32 size, const TestLightmapRegions& regions)
    {
        ShaderBindingLayout::LightmapUBO lightmapData{};
        lightmapData.Enabled = 1;
        lightmapData.Intensity = 1.0f;
        lightmapData.TexelSize = 1.0f;

        LightmapSampleHarness harness;
        harness.LightmapUbo = UniformBuffer::Create(
            ShaderBindingLayout::LightmapUBO::GetSize(), ShaderBindingLayout::UBO_LIGHTMAP);
        if (harness.LightmapUbo)
            harness.LightmapUbo->SetData(&lightmapData, ShaderBindingLayout::LightmapUBO::GetSize());

        harness.RegionUbo = UniformBuffer::Create(sizeof(TestLightmapRegions), 2);
        if (harness.RegionUbo)
            harness.RegionUbo->SetData(&regions, sizeof(regions));

        harness.ShaderProgram = Shader::Create("assets/shaders/tests/LightmapPagedSampling.glsl");

        FramebufferSpecification outputSpec;
        outputSpec.Width = size;
        outputSpec.Height = size;
        outputSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
        harness.Output = Framebuffer::Create(outputSpec);
        return harness;
    }

    TArray64<u8> DrawLightmapSample(u32 size, Ref<Shader>& shader,
                                    Ref<Framebuffer>& output,
                                    const std::function<void()>& publishInput)
    {
        SubmitFrame(
            [&]()
            {
                output->Bind();
                RenderCommand::SetViewport(0, 0, size, size);
                RenderCommand::SetDepthTest(false);
                RenderCommand::SetDepthMask(false);
                RenderCommand::SetBlendState(false);
                RenderCommand::DisableCulling();
                shader->Bind();
                publishInput();
                HeapBinding::FlushOffsets();

                const auto triangle = MeshPrimitives::GetFullscreenTriangle();
                triangle->Bind();
                RenderCommand::DrawIndexed(triangle);

                auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
                RHI::Barrier toRead{};
                toRead.Resource = output->GetColorAttachmentHandle(0);
                toRead.Before = RHI::Access::ColorAttachmentWrite;
                toRead.After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toRead, 1 });
            });

        auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
        EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 1u);
        EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);

        TArray64<u8> rendered;
        auto* vkOutput = static_cast<VulkanFramebuffer*>(output.Raw());
        if (vkOutput->GetColorAttachmentImage(0) == nullptr ||
            !vkOutput->GetColorAttachmentImage(0)->GetData(rendered, 0))
        {
            ADD_FAILURE() << "lightmap output readback failed";
        }
        return rendered;
    }

    std::unique_ptr<VulkanDevice> m_Device;
    std::optional<ScopedVulkanApiSelection> m_Selection;
    VkCommandBuffer m_Cmd = VK_NULL_HANDLE;
    VkFence m_Fence = VK_NULL_HANDLE;
    // Per-chain auxiliary-resource hook; reset it between chains.
    std::function<void(RenderGraph&, FrameBlackboard&)> m_ExtraSetup;
    // The LAST access the chain performs on the output attachment before the
    // harness's readback barrier. ColorAttachmentWrite for a plain
    // draw-terminated chain; a pass whose Setup EXTRACTS attachment 0 leaves
    // it transfer-READ, and lowering the barrier's src scope from the wrong
    // access is a WRITE_AFTER_READ hazard the sync validation names (the
    // layout half is tracker-exact either way). TAA extracts its attachment 1.
    RHI::Access m_OutputBarrierBefore = RHI::Access::ColorAttachmentWrite;
    // Runs inside the frame right after the graph executes (barriers a tenant
    // needs before reading back a resource the chain wrote); reset it after.
    std::function<void()> m_AfterExecute;
    // Restore flags — see TearDown. A tenant that shuts down a
    // production (GL-currency) renderer static to re-home it on Vulkan sets
    // its flag IMMEDIATELY (before its own Init), so the restore happens even
    // when the tenant fails mid-way.
    bool m_ReinitShaderDebugDrawOnTearDown = false;
    bool m_ReinitParticleBatchRendererOnTearDown = false;
    bool m_ShutdownDescriptorHeapOnTearDown = false;
    bool m_PreviousDescriptorHeapEnabled = false;
    bool m_HadOpenGlContext = false;
};

TEST_F(VulkanPassSuite, BackendShutdownReleasesHeapNullImagesAndFrameArenaBeforeTheMemoryCensus)
{
    auto& tracker = RendererMemoryTracker::GetInstance();
    const RendererMemoryReport before = tracker.BuildReport();
    ASSERT_EQ(before.Observation.Backend, MemoryBackend::Vulkan);
    ASSERT_TRUE(before.Observation.HasAllocatorTotals);

    // Create the actual context-owned survivors from the Runtime teardown:
    // descriptor/sampler heaps, typed null images and both frame-arena slots.
    m_ShutdownDescriptorHeapOnTearDown = true;
    ASSERT_TRUE(VulkanDescriptorHeapBackend::InstallOntoEngineHeap());
    ASSERT_TRUE(VulkanSamplerHeap::Get().EnsureCreated());
    VulkanDescriptorHeapBackend::Get().WarmNullSampledSlots();
    ASSERT_NE(VulkanDescriptorHeapBackend::Get().NullStorageDescriptor(RHI::Format::R32UInt), 0u);
    VulkanFrameArena::Get().BeginFrame(0);
    ASSERT_NE(VulkanFrameArena::Get().GetSlotBuffer(0), VK_NULL_HANDLE);
    ASSERT_NE(VulkanFrameArena::Get().GetSlotBuffer(1), VK_NULL_HANDLE);
    ASSERT_NE(VulkanFrameArena::Get().GetNullBlockAddress(), 0u);
    const RendererMemoryReport populated = tracker.BuildReport();
    ASSERT_GE(populated.Observation.AllocationBytes, before.Observation.AllocationBytes);
    ASSERT_GE(populated.Observation.AllocationBytes - before.Observation.AllocationBytes,
              2u * VulkanFrameArena::Get().GetSlotCapacityBytes());
    ASSERT_GT(populated.Gpu.LiveBytes, before.Gpu.LiveBytes);
    ASSERT_GT(VulkanResourceHeap::Get().GetReservedSlots(), 0u);

    // Exercise the production dispatch hook, while the tracker and device
    // remain alive. A fixture-only cleanup could conceal the original defect.
    RenderCommand::ShutdownGpuResources();
    const RendererMemoryReport released = tracker.BuildReport();
    EXPECT_EQ(released.Gpu.LiveBytes, before.Gpu.LiveBytes);
    EXPECT_EQ(released.Gpu.RetiringBytes, before.Gpu.RetiringBytes);
    EXPECT_EQ(released.Observation.AllocationBytes, before.Observation.AllocationBytes);
    EXPECT_EQ(released.Observation.AllocationCount, before.Observation.AllocationCount);
    EXPECT_EQ(VulkanResourceHeap::Get().GetReservedSlots(), 0u);
    EXPECT_EQ(VulkanSamplerHeap::Get().GetLiveSlotCount(), 0u);
    EXPECT_EQ(VulkanFrameArena::Get().GetSlotBuffer(0), VK_NULL_HANDLE);
    EXPECT_EQ(VulkanFrameArena::Get().GetSlotBuffer(1), VK_NULL_HANDLE);

    RenderCommand::ShutdownGpuResources();
    const RendererMemoryReport repeated = tracker.BuildReport();
    EXPECT_EQ(repeated.Gpu.ResidentBytes(), released.Gpu.ResidentBytes());
    EXPECT_EQ(repeated.Observation.AllocationBytes, released.Observation.AllocationBytes);
    EXPECT_EQ(repeated.Observation.AllocationCount, released.Observation.AllocationCount);
}

TEST_F(VulkanPassSuite, PagedRgba16fLightmapSamplesEveryLayerThroughSlot16)
{
    constexpr u32 kSize = 32;
    constexpr std::array<u16, 4> kRed{ 0x3C00u, 0x0000u, 0x0000u, 0x3C00u };
    constexpr std::array<u16, 4> kGreen{ 0x0000u, 0x3C00u, 0x0000u, 0x3C00u };
    constexpr std::array<u16, 4> kBlue{ 0x0000u, 0x0000u, 0x3C00u, 0x3C00u };

    m_ShutdownDescriptorHeapOnTearDown = true;
    ASSERT_TRUE(VulkanDescriptorHeapBackend::InstallOntoEngineHeap());
    RHI::DescriptorHeap::Get().SetEnabled(true);
    ASSERT_TRUE(RHI::DescriptorHeap::Get().IsEnabled());

    Texture2DArraySpecification arraySpec;
    arraySpec.Width = 1;
    arraySpec.Height = 1;
    arraySpec.Layers = 3;
    arraySpec.Format = Texture2DArrayFormat::RGBA16F;
    arraySpec.GenerateMipmaps = false;
    auto atlas = Texture2DArray::Create(arraySpec);
    ASSERT_TRUE(atlas);

    // Exercise both upload routes: layers 0/1 take the one-shot path before a
    // recording exists, while page 2 is staged into the live command buffer.
    atlas->SetLayerData(0, kRed.data(), 1, 1);
    atlas->SetLayerData(1, kGreen.data(), 1, 1);

    const glm::vec4 fullPage{ 1.0f, 1.0f, 0.0f, 0.0f };
    const TestLightmapRegions regions{
        .First = EncodeLightmapRegion(fullPage, 0),
        .Second = EncodeLightmapRegion(fullPage, 1),
        .Third = EncodeLightmapRegion(fullPage, 2),
    };
    auto harness = CreateLightmapSampleHarness(kSize, regions);
    ASSERT_TRUE(harness.LightmapUbo);
    ASSERT_TRUE(harness.RegionUbo);
    ASSERT_TRUE(harness.ShaderProgram);
    ASSERT_EQ(harness.ShaderProgram->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    ASSERT_TRUE(harness.Output);

    VulkanFrameArena::Get().BeginFrame(0);
    const auto rendered = DrawLightmapSample(
        kSize, harness.ShaderProgram, harness.Output,
        [&]()
        {
            atlas->SetLayerData(2, kBlue.data(), 1, 1);
            const RHI::HeapOffset offset = HeapBinding::PublishTextureOffsetAndBind(
                ShaderBindingLayout::TEX_LIGHTMAP, atlas->GetRHIHandle(),
                RHI::HeapSlotLifetime::Persistent, {}, RHI::NullSamplerKind::Texture2DArray);
            EXPECT_TRUE(offset.IsValid());
        });
    ASSERT_EQ(rendered.Num(), static_cast<sizet>(kSize) * kSize * 4);
    const auto pixel = [&](u32 x, u32 y)
    {
        const auto i = (static_cast<sizet>(y) * kSize + x) * 4;
        return std::array<int, 4>{ rendered[i], rendered[i + 1], rendered[i + 2], rendered[i + 3] };
    };
    EXPECT_EQ(pixel(5, 16), (std::array<int, 4>{ 255, 0, 0, 255 })) << "first region must decode page 0";
    EXPECT_EQ(pixel(16, 16), (std::array<int, 4>{ 0, 255, 0, 255 })) << "second region must decode page 1";
    EXPECT_EQ(pixel(27, 16), (std::array<int, 4>{ 0, 0, 255, 255 }))
        << "third region must decode page 2, including the mid-frame upload";
}

TEST_F(VulkanPassSuite, Rgba16fLightmapTypedArrayNullFallbackIsTransparentBlack)
{
    constexpr u32 kSize = 32;

    m_ShutdownDescriptorHeapOnTearDown = true;
    ASSERT_TRUE(VulkanDescriptorHeapBackend::InstallOntoEngineHeap());
    RHI::DescriptorHeap::Get().SetEnabled(true);
    ASSERT_TRUE(RHI::DescriptorHeap::Get().IsEnabled());

    const glm::vec4 fullPage{ 1.0f, 1.0f, 0.0f, 0.0f };
    const TestLightmapRegions regions{ fullPage, fullPage, fullPage };
    auto harness = CreateLightmapSampleHarness(kSize, regions);
    ASSERT_TRUE(harness.LightmapUbo);
    ASSERT_TRUE(harness.RegionUbo);
    ASSERT_TRUE(harness.ShaderProgram);
    ASSERT_EQ(harness.ShaderProgram->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    ASSERT_TRUE(harness.Output);

    VulkanFrameArena::Get().BeginFrame(0);
    const auto rendered = DrawLightmapSample(
        kSize, harness.ShaderProgram, harness.Output,
        [&]()
        {
            HeapBinding::PublishTextureOffsetAndBind(
                ShaderBindingLayout::TEX_LIGHTMAP, RHI::NullResource,
                RHI::HeapSlotLifetime::Persistent, {}, RHI::NullSamplerKind::Texture2DArray);
            EXPECT_EQ(HeapBinding::StagedOffsetAt(ShaderBindingLayout::TEX_LIGHTMAP).Value,
                      RHI::NullOffsetForSamplerKind(RHI::NullSamplerKind::Texture2DArray));
        });
    ASSERT_EQ(rendered.Num(), static_cast<sizet>(kSize) * kSize * 4);
    const auto i = (static_cast<sizet>(16) * kSize + 16) * 4;
    EXPECT_EQ((std::array<u8, 4>{ rendered[i], rendered[i + 1], rendered[i + 2], rendered[i + 3] }),
              (std::array<u8, 4>{ 0, 0, 0, 0 }));
}

TEST_F(VulkanPassSuite, FxaaPassMatchesTheGoldenThroughTheRenderGraph)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    // --- preloaded content ---------------------------------------------------
    const std::vector<f32> pattern = MakeHardEdgePattern(kSize);
    TArray64<u8> patternRgba8(static_cast<sizet>(kSize) * kSize * 4);
    for (sizet i = 0; i < patternRgba8.Num(); ++i)
    {
        patternRgba8[i] = static_cast<u8>(std::lround(std::clamp(pattern[i], 0.0f, 1.0f) * 255.0f));
    }
    TextureSpecification patternSpec;
    patternSpec.Width = kSize;
    patternSpec.Height = kSize;
    patternSpec.Format = ImageFormat::RGBA8;
    patternSpec.GenerateMips = false;
    auto patternTexture = Texture2D::Create(patternSpec);
    ASSERT_NE(patternTexture, nullptr);
    patternTexture->SetData(patternRgba8.GetData(), static_cast<u32>(patternRgba8.Num()));

    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready)
        << "FullscreenBlit.glsl must compile through shaderc(vulkan_1_4) — its OLO_VULKAN pulling branch";

    // The FXAA UBO occupies binding 7 from creation (the GL-parity ctor
    // publish); TexelSize matches the golden's 1/128 pair.
    PostProcessUBOData uboData{};
    uboData.TexelSizeX = 1.0f / static_cast<f32>(kSize);
    uboData.TexelSizeY = 1.0f / static_cast<f32>(kSize);
    uboData.InverseScreenWidth = 1.0f / static_cast<f32>(kSize);
    uboData.InverseScreenHeight = 1.0f / static_cast<f32>(kSize);
    auto postProcessUbo = UniformBuffer::Create(sizeof(PostProcessUBOData), 7);
    postProcessUbo->SetData(&uboData, sizeof(uboData));

    // FullscreenBlit's fragment stage reads DRSParams (binding 33) to clamp
    // its UV; the real pipeline always keeps this bound. The default bounds
    // (1,1) mean DRS-inactive. Without it the Vulkan root entry is a null
    // address and every sample collapses to texel (0,0).
    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));

    // --- the graph -----------------------------------------------------------
    RenderGraph graph;
    // Pool materialization is opt-in; the production pipeline enables it in
    // Renderer3DRenderGraphSetup. Without it every pooled physical stays
    // empty and pass resolves null (reason 'framebuffer-resolve-null').
    graph.SetTransientMaterializationEnabled(true);
    RGResourceDesc fbDesc;
    fbDesc.Kind = RGResourceHandle::Kind::Framebuffer;
    fbDesc.Format = RGResourceFormat::RGBA8UNorm;
    fbDesc.Width = kSize;
    fbDesc.Height = kSize;

    auto& blackboard = graph.GetBlackboard();
    // The producer's target stays POOLED — the pool-materialization path is
    // part of what this fixture exercises. The OUTPUT gets caller-supplied
    // backing so the readback owns a physical that survives the frame
    // teardown (post-Execute pool resolves are torn down by design).
    blackboard.Post.PostProcessColor =
        graph.DeclareTransientFramebuffer(ResourceNames::PostProcessColor, fbDesc);
    FramebufferSpecification outputSpec;
    outputSpec.Width = kSize;
    outputSpec.Height = kSize;
    outputSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    Ref<Framebuffer> outputFramebuffer = Framebuffer::Create(outputSpec);
    ASSERT_TRUE(outputFramebuffer);
    blackboard.Post.FXAAColor =
        graph.DeclareTransientFramebuffer(ResourceNames::FXAAColor, fbDesc, outputFramebuffer);
    ASSERT_TRUE(blackboard.Post.PostProcessColor.IsValid());
    ASSERT_TRUE(blackboard.Post.FXAAColor.IsValid());

    auto producer = Ref<PatternProducerPass>::Create(patternTexture, blitShader);
    graph.AddNode(producer);

    auto fxaa = Ref<FXAARenderPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    fxaa->Init(initSpec);
    // m_Enabled defaults to false (the pipeline drives it from
    // PostProcessSettings); a disabled FXAA declares no output in Setup and
    // silently early-returns in Execute.
    fxaa->SetEnabled(true);
    graph.AddNode(fxaa);

    graph.SetFinalPass("FXAAPass");
    graph.BuildFrameGraph();

    // Setup-time seam: the versioned-input scan must have matched the
    // producer's (PostProcessColor, PostProcessColorTexture@…) pair — an
    // invalid handle here means FXAA::Execute will silently early-return.
    EXPECT_TRUE(fxaa->GetPrimaryInputTextureHandle().IsValid())
        << "FXAA's versioned-input scan found no producer texture view";
    EXPECT_TRUE(fxaa->GetPrimaryOutputFramebufferHandle().IsValid());
    // Diagnostic on failure only: the plan dump separates "planned but not
    // materialized" from "never planned" (it cracked the materialization-gate
    // bug); quiet on green runs.
    if (::testing::Test::HasFailure())
    {
        for (const auto& entry : graph.GetTransientPlan())
        {
            std::cout << "[plan] " << entry.Resource.ToView() << " willAlloc=" << entry.WillAllocate << " skip='"
                      << entry.SkipReason.ToView() << "' reachable=" << entry.Reachable << " first='" << entry.FirstPass.ToView()
                      << "' last='" << entry.LastPass.ToView() << "'\n";
        }
    }

    // --- execute through the global backend's bracket ------------------------
    // No gtest fatals inside the lambda: a fatal there skips EndRecording and
    // the failure cascades into teardown asserts that bury the real cause.
    SubmitFrame(
        [&]()
        {
            graph.Execute();

            // COLOR_ATTACHMENT after FXAA's draw; the steady-state readback
            // below wants SHADER_READ_ONLY.
            auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
            RHI::Barrier toSampled{};
            toSampled.Resource = outputFramebuffer->GetColorAttachmentHandle(0);
            toSampled.Before = RHI::Access::ColorAttachmentWrite;
            toSampled.After = RHI::Access::ShaderSampleRead;
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
        });

    // Execute-time seams: the producer's resolve guard, and FXAA's guard
    // chain (GetTarget() is null exactly when Execute early-returned).
    EXPECT_TRUE(producer->DidDraw) << "the producer pass early-returned (its framebuffer resolve failed)";
    EXPECT_TRUE(fxaa->GetTarget()) << "FXAARenderPass::Execute early-returned (input/output/shader guard)";
    // Zero-resolve-failures contract: the context records every execute-path
    // resolve failure with its reason — any entry is a silent early-return.
    for (const auto& failure : graph.GetResolveFailures())
    {
        ADD_FAILURE() << "graph resolve failure: pass='" << failure.PassName.ToView() << "' reason='" << failure.Reason.ToView()
                      << "' x" << failure.Count;
    }
    // Draw-count contract: producer + FXAA prepare exactly one draw each and
    // nothing drops through PrepareDraw's guard chain.
    {
        auto& vkApi = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
        EXPECT_EQ(vkApi.GetPreparedDrawsThisRecording(), 2u) << "producer + FXAA must each prepare exactly one draw";
        EXPECT_EQ(vkApi.GetDroppedDrawsThisRecording(), 0u) << "a dropped draw means a silent PrepareDraw failure";
    }

    // Bisect probe: the producer's POOLED target must hold the pattern (its
    // physical Ref persists past Execute until the next registry rebuild).
    // White at (120, 8) separates "producer drew black" from "FXAA read black".
    {
        auto intermediateFramebuffer = graph.ResolveFramebuffer(blackboard.Post.PostProcessColor);
        ASSERT_TRUE(intermediateFramebuffer) << "pooled canonical PostProcessColor must resolve after Execute";
        auto* vkIntermediate = static_cast<VulkanFramebuffer*>(intermediateFramebuffer.Raw());
        TArray64<u8> mid;
        ASSERT_TRUE(vkIntermediate->GetColorAttachmentImage(0)->GetData(mid, 0));
        ASSERT_EQ(mid.Num(), static_cast<sizet>(kSize) * kSize * 4);
        const sizet whiteIdx = ((static_cast<sizet>(8) * kSize) + 120) * 4;
        const sizet blackIdx = ((static_cast<sizet>(8) * kSize) + 8) * 4;
        EXPECT_GT(static_cast<int>(mid[whiteIdx]), 200)
            << "the producer's blit lost the pattern's white half — intermediate (120,8)=[" << +mid[whiteIdx] << ","
            << +mid[whiteIdx + 1] << "," << +mid[whiteIdx + 2] << "," << +mid[whiteIdx + 3] << "], (8,8)=["
            << +mid[blackIdx] << "," << +mid[blackIdx + 1] << "," << +mid[blackIdx + 2] << "," << +mid[blackIdx + 3]
            << "]";
    }

    // --- golden comparison (the pilot's exact bar) ---------------------------
    auto* vkOutput = static_cast<VulkanFramebuffer*>(outputFramebuffer.Raw());
    ASSERT_NE(vkOutput->GetColorAttachmentImage(0), nullptr);
    TArray64<u8> rendered;
    ASSERT_TRUE(vkOutput->GetColorAttachmentImage(0)->GetData(rendered, 0));
    ASSERT_EQ(rendered.Num(), static_cast<sizet>(kSize) * kSize * 4);

    int goldenW = 0;
    int goldenH = 0;
    int goldenChannels = 0;
    stbi_uc* golden = stbi_load("assets/tests/golden/fxaa_hard_edge.png", &goldenW, &goldenH, &goldenChannels, 4);
    ASSERT_NE(golden, nullptr) << "golden missing: assets/tests/golden/fxaa_hard_edge.png";
    ASSERT_EQ(goldenW, static_cast<int>(kSize));
    ASSERT_EQ(goldenH, static_cast<int>(kSize));

    f64 sumSquares = 0.0;
    for (sizet i = 0; i < rendered.Num(); ++i)
    {
        const f64 diff = (static_cast<f64>(rendered[i]) - static_cast<f64>(golden[i])) / 255.0;
        sumSquares += diff * diff;
    }
    stbi_image_free(golden);
    const f64 rmse = std::sqrt(sumSquares / static_cast<f64>(rendered.Num()));
    if (rmse >= 0.02)
    {
        // Diagnosis aid: dump what actually rendered so the failure can be
        // LOOKED at (the repo's visual-verification rule), plus probe pixels.
        stbi_write_png("assets/tests/visual/vulkan_pass_suite_fxaa_FAILED.png", static_cast<int>(kSize),
                       static_cast<int>(kSize), 4, rendered.GetData(), static_cast<int>(kSize) * 4);
        const auto px = [&](u32 x, u32 y)
        {
            const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
            return std::format("({},{})=[{},{},{},{}]", x, y, rendered[i], rendered[i + 1], rendered[i + 2],
                               rendered[i + 3]);
        };
        ADD_FAILURE() << "probe pixels: " << px(8, 8) << " " << px(120, 8) << " " << px(8, 120) << " "
                      << px(120, 120) << " " << px(64, 64)
                      << " — dumped assets/tests/visual/vulkan_pass_suite_fxaa_FAILED.png";
    }
    EXPECT_LT(rmse, 0.02) << "FXAA through the render graph must match the GL golden (pilot bar)";

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), 0u) << "the graph execution must not fall through to a stub";
}

// =============================================================================
// Single-pass tenants — one test per ported pass, on the RunSinglePassChain
// harness. Contract style: analytic (the pass's defining property asserted on
// pixels), not golden — self-contained, no GL-side generation step.
// =============================================================================

TEST_F(VulkanPassSuite, VignettePassDarkensCornersThroughTheRenderGraph)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    auto whiteInput = MakeSolidTexture(kSize, 255, 255, 255, 255);
    ASSERT_NE(whiteInput, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    // vignette = smoothstep(0.5, 0.5 - smoothness, dist * (1 + intensity)):
    // at intensity 1.0 / smoothness 0.15 the centre keeps factor 1.0 while
    // every probe corner's scaled distance sits far past the outer edge —
    // factor 0. White input therefore reads white centre, black corners.
    PostProcessUBOData uboData{};
    uboData.VignetteIntensity = 1.0f;
    uboData.VignetteSmoothness = 0.15f;
    uboData.InverseScreenWidth = 1.0f / static_cast<f32>(kSize);
    uboData.InverseScreenHeight = 1.0f / static_cast<f32>(kSize);
    auto postProcessUbo = UniformBuffer::Create(sizeof(PostProcessUBOData), 7);
    postProcessUbo->SetData(&uboData, sizeof(uboData));
    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));

    auto vignette = Ref<VignetteRenderPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    vignette->Init(initSpec);
    vignette->SetEnabled(true);

    auto producer = Ref<PatternProducerPass>::Create(whiteInput, blitShader);
    const auto rendered = RunSinglePassChain(kSize, producer, vignette, "VignettePass",
                                             ResourceNames::VignetteColor,
                                             [](FrameBlackboard& blackboard, RGFramebufferHandle handle)
                                             { blackboard.Post.VignetteColor = handle; });
    ASSERT_EQ(rendered.Num(), static_cast<sizet>(kSize) * kSize * 4);

    const auto luma = [&](u32 x, u32 y)
    {
        const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
        return static_cast<int>(rendered[i]);
    };
    EXPECT_GE(luma(64, 64), 250) << "the vignette factor at the centre must be ~1 (white survives)";
    for (const auto& [x, y] : { std::pair<u32, u32>{ 8, 8 }, { 120, 8 }, { 8, 120 }, { 120, 120 } })
    {
        EXPECT_LE(luma(x, y), 10) << "corner (" << x << "," << y << ") must be fully vignetted to black";
    }

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), 0u);
}

TEST_F(VulkanPassSuite, ChromaticAberrationSplitsChannelsAcrossAnOffCentreEdge)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    // Edge at x=96 (uv 0.75) — well off-centre, where dir is large. The
    // shader samples R at uv + dir*offset (outward), B at uv - dir*offset
    // (inward), G centred.
    auto edgeInput = MakeVerticalEdgeTexture(kSize, 96);
    ASSERT_NE(edgeInput, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    PostProcessUBOData uboData{};
    uboData.ChromaticAberrationIntensity = 0.2f;
    uboData.InverseScreenWidth = 1.0f / static_cast<f32>(kSize);
    uboData.InverseScreenHeight = 1.0f / static_cast<f32>(kSize);
    auto postProcessUbo = UniformBuffer::Create(sizeof(PostProcessUBOData), 7);
    postProcessUbo->SetData(&uboData, sizeof(uboData));
    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));

    auto chromAb = Ref<ChromaticAberrationRenderPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    chromAb->Init(initSpec);
    chromAb->SetEnabled(true);

    auto producer = Ref<PatternProducerPass>::Create(edgeInput, blitShader);
    const auto rendered = RunSinglePassChain(kSize, producer, chromAb, "ChromAberrationPass",
                                             ResourceNames::ChromAbColor,
                                             [](FrameBlackboard& blackboard, RGFramebufferHandle handle)
                                             { blackboard.Post.ChromAbColor = handle; });
    ASSERT_EQ(rendered.Num(), static_cast<sizet>(kSize) * kSize * 4);

    const auto px = [&](u32 x, u32 y)
    {
        const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
        return std::array<int, 3>{ rendered[i], rendered[i + 1], rendered[i + 2] };
    };

    // x=94, y=64: uv.x 0.7383, dir.x 0.2383, shift 0.0477 — R's sample lands
    // RIGHT of the edge (white), B's lands LEFT (black), G centred (black):
    // a pure red fringe. All sample points sit > 4 texels from the edge, so
    // bilinear filtering cannot soften the contract.
    const auto fringe = px(94, 64);
    EXPECT_GT(fringe[0], 200) << "R must have sampled the white side (outward shift)";
    EXPECT_LT(fringe[1], 50) << "G stays centred on the black side";
    EXPECT_LT(fringe[2], 50) << "B must have sampled the black side (inward shift)";

    // Far field: deep black (all three shifted samples stay black) and deep
    // white (all stay white) must pass through unsplit.
    const auto deepBlack = px(32, 64);
    EXPECT_LT(deepBlack[0], 10);
    EXPECT_LT(deepBlack[1], 10);
    EXPECT_LT(deepBlack[2], 10);
    const auto deepWhite = px(120, 64);
    EXPECT_GT(deepWhite[0], 245);
    EXPECT_GT(deepWhite[1], 245);
    EXPECT_GT(deepWhite[2], 245);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), 0u);
}

TEST_F(VulkanPassSuite, ColorGradingIdentityLutPassesThePatternThrough)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    // The pass imports its own identity LUT at creation — with it, grading
    // is a passthrough, so the hard-edge pattern must survive byte-for-byte
    // (small tolerance for the 256x16 strip's bilinear fetch).
    const std::vector<f32> pattern = MakeHardEdgePattern(kSize);
    TArray64<u8> patternRgba8(static_cast<sizet>(kSize) * kSize * 4);
    for (sizet i = 0; i < patternRgba8.Num(); ++i)
        patternRgba8[i] = static_cast<u8>(std::lround(std::clamp(pattern[i], 0.0f, 1.0f) * 255.0f));
    TextureSpecification patternSpec;
    patternSpec.Width = kSize;
    patternSpec.Height = kSize;
    patternSpec.Format = ImageFormat::RGBA8;
    patternSpec.GenerateMips = false;
    auto patternTexture = Texture2D::Create(patternSpec);
    ASSERT_NE(patternTexture, nullptr);
    patternTexture->SetData(patternRgba8.GetData(), static_cast<u32>(patternRgba8.Num()));

    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    // The pass binds a PostProcessUBO its shader never declares (a known
    // dead bind — zero-address warn-once on this backend); the DRS UBO
    // feeds the producer's blit.
    PostProcessUBOData uboData{};
    auto postProcessUbo = UniformBuffer::Create(sizeof(PostProcessUBOData), 7);
    postProcessUbo->SetData(&uboData, sizeof(uboData));
    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));

    auto grading = Ref<ColorGradingRenderPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    grading->Init(initSpec);
    grading->SetEnabled(true);

    auto producer = Ref<PatternProducerPass>::Create(patternTexture, blitShader);
    const auto rendered = RunSinglePassChain(kSize, producer, grading, "ColorGradingPass",
                                             ResourceNames::ColorGradingColor,
                                             [](FrameBlackboard& blackboard, RGFramebufferHandle handle)
                                             { blackboard.Post.ColorGradingColor = handle; });
    ASSERT_EQ(rendered.Num(), patternRgba8.Num());

    u32 maxDiff = 0;
    for (sizet i = 0; i < rendered.Num(); i += 4)
    {
        for (sizet c = 0; c < 3; ++c)
        {
            const u32 diff = static_cast<u32>(
                std::abs(static_cast<int>(rendered[i + c]) - static_cast<int>(patternRgba8[i + c])));
            maxDiff = std::max(maxDiff, diff);
        }
    }
    // One 33-tile LUT step is 255/32 ≈ 8: the identity round trip through an
    // 8-bit strip loses up to a step to the intra-tile bilinear + inter-tile
    // z-mix quantization. The old floor of 2 was calibrated while the Vulkan
    // LUT upload was a stub — the pass detected the null LUT and PASSED THE
    // PATTERN THROUGH untouched, so the tolerance measured the disabled path,
    // not LUT sampling (#691: the raw-texture family made the LUT
    // real, and the measured max error is exactly one LUT quantum). Follow-up
    // recorded in the PR: capture the same tenant scene through the GL pass
    // and pin both backends to a shared bound.
    EXPECT_LE(maxDiff, 9u) << "identity LUT must stay within one 33-tile LUT quantum (255/32) of the pattern";
}

TEST_F(VulkanPassSuite, EasuPreservesAConstantFieldAtIdentityScale)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    // EASU is a convolution with normalised weights: a constant field must
    // come out constant regardless of the kernel's edge adaptation. The pass
    // owns its EASUParams UBO (binding 45) and reads the SceneColor family —
    // the producer is redirected there.
    auto grayInput = MakeSolidTexture(kSize, 128, 128, 128, 255);
    ASSERT_NE(grayInput, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));

    auto easu = Ref<EASURenderPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    easu->Init(initSpec);
    easu->SetEnabled(true);

    auto producer = Ref<PatternProducerPass>::Create(
        grayInput, blitShader, std::string(ResourceNames::SceneColor),
        std::string(ResourceNames::SceneColorTexture),
        [](FrameBlackboard& blackboard) -> RGFramebufferHandle&
        { return blackboard.Scene.SceneColor; });
    const auto rendered = RunSinglePassChain(kSize, producer, easu, "EASUPass", ResourceNames::EASUColor,
                                             [](FrameBlackboard& blackboard, RGFramebufferHandle handle)
                                             { blackboard.Post.EASUColor = handle; });
    ASSERT_EQ(rendered.Num(), static_cast<sizet>(kSize) * kSize * 4);

    for (const auto& [x, y] :
         { std::pair<u32, u32>{ 8, 8 }, { 120, 8 }, { 64, 64 }, { 8, 120 }, { 120, 120 } })
    {
        const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
        for (sizet c = 0; c < 3; ++c)
        {
            EXPECT_NEAR(static_cast<int>(rendered[i + c]), 128, 2)
                << "EASU of a constant field must stay constant at (" << x << "," << y << ") channel " << c;
        }
    }
}

TEST_F(VulkanPassSuite, DofFocusGatesTheBlurThroughAnImportedDepth)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    // Two chains over the same edge input with an imported uniform depth of
    // 0.0 (linearises to CameraNear): focus AT the near plane must pass the
    // hard edge through untouched; focus pushed far away must soften it.
    // Two-sided so a DOF that never blurs — or always blurs — fails.
    auto edgeInput = MakeVerticalEdgeTexture(kSize, 96);
    ASSERT_NE(edgeInput, nullptr);
    auto depthTexture = MakeSolidTexture(kSize, 0, 0, 0, 255);
    ASSERT_NE(depthTexture, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));
    auto postProcessUbo = UniformBuffer::Create(sizeof(PostProcessUBOData), 7);

    m_ExtraSetup = [&](RenderGraph& graph, FrameBlackboard& blackboard)
    {
        RGResourceDesc depthDesc;
        depthDesc.Kind = RGResourceHandle::Kind::Texture2D;
        depthDesc.Format = RGResourceFormat::RGBA8UNorm;
        depthDesc.Width = kSize;
        depthDesc.Height = kSize;
        blackboard.Scene.SceneDepth =
            graph.ImportTextureHandle(ResourceNames::SceneDepth, depthTexture->GetRHIHandle(), depthDesc);
    };

    const auto runChain = [&](f32 focusDistance) -> TArray64<u8>
    {
        PostProcessUBOData uboData{};
        uboData.DOFFocusDistance = focusDistance;
        uboData.DOFFocusRange = 1.0f;
        uboData.DOFBokehRadius = 8.0f;
        uboData.CameraNear = 0.1f;
        uboData.CameraFar = 100.0f;
        uboData.InverseScreenWidth = 1.0f / static_cast<f32>(kSize);
        uboData.InverseScreenHeight = 1.0f / static_cast<f32>(kSize);
        uboData.TexelSizeX = 1.0f / static_cast<f32>(kSize);
        uboData.TexelSizeY = 1.0f / static_cast<f32>(kSize);
        postProcessUbo->SetData(&uboData, sizeof(uboData));

        auto dof = Ref<DOFRenderPass>::Create();
        FramebufferSpecification initSpec;
        initSpec.Width = kSize;
        initSpec.Height = kSize;
        initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
        dof->Init(initSpec);
        dof->SetEnabled(true);

        auto producer = Ref<PatternProducerPass>::Create(edgeInput, blitShader);
        return RunSinglePassChain(kSize, producer, dof, "DOFPass", ResourceNames::DOFColor,
                                  [](FrameBlackboard& blackboard, RGFramebufferHandle handle)
                                  { blackboard.Post.DOFColor = handle; });
    };

    // Focus at the near plane (depth 0 linearises to 0.1): coc 0, passthrough.
    const auto inFocus = runChain(0.1f);
    ASSERT_EQ(inFocus.Num(), static_cast<sizet>(kSize) * kSize * 4);
    const auto redAt = [kSize](const TArray64<u8>& img, u32 x, u32 y)
    { return static_cast<int>(img[(static_cast<sizet>(y) * kSize + x) * 4]); };
    EXPECT_LE(redAt(inFocus, 94, 64), 5) << "in focus: the black side must stay black";
    EXPECT_GE(redAt(inFocus, 98, 64), 250) << "in focus: the white side must stay white";

    // Focus at 50 (coc saturates to 1): the 8px bokeh disc must mix both
    // sides of the edge — the pixel two texels into the white side reads a
    // blend, not pure white.
    const auto outOfFocus = runChain(50.0f);
    ASSERT_EQ(outOfFocus.Num(), static_cast<sizet>(kSize) * kSize * 4);
    const int blurred = redAt(outOfFocus, 98, 64);
    EXPECT_GT(blurred, 30) << "out of focus: not black — the disc still covers white texels";
    EXPECT_LT(blurred, 225) << "out of focus: the hard edge must have softened";

    m_ExtraSetup = nullptr;
}

TEST_F(VulkanPassSuite, SnowBlurAddsTheDiffusedSnowHalfIntoSceneColorInPlace)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    // Issue #1451: the snow blur reads the diffusion hand-off lane (scene
    // attachment 4: diffuse half in .rgb, -snowWeight in .a) and ADDS
    // `strength * (blur(diffuse) - diffuse)` into scene colour in place — the
    // SkinDiffusionPass shape, with no output of its own. So the chain here is
    // producer -> SceneColor (a backed framebuffer the test reads back) and the
    // pass blending into that same framebuffer, with the hand-off and a
    // uniform depth stand-in imported under the blackboard names Setup reads.
    //
    // The hand-off is a vertical edge at x=96 at full snow weight (a = -1).
    // Depth is uniform and BlurFalloff is 0, so every depth weight is exactly
    // 1 and the blur is the plain normalized cross: from x=94 with an 8-texel
    // radius the four +x taps (x+8..x+32) land on white, so
    // sum(gauss[1..4]) / totalWeight = 0.218 of white is added (~56/255).
    // The lever is SSSIntensity: 0 adds exactly nothing.
    auto edgeInput = MakeVerticalEdgeTexture(kSize, 96);
    ASSERT_NE(edgeInput, nullptr);
    auto depthTexture = MakeSolidTexture(kSize, 0, 0, 0, 255);
    ASSERT_NE(depthTexture, nullptr);
    TArray64<f32> handoffPixels(static_cast<sizet>(kSize) * kSize * 4);
    for (u32 y = 0; y < kSize; ++y)
    {
        for (u32 x = 0; x < kSize; ++x)
        {
            const f32 v = x >= 96u ? 1.0f : 0.0f;
            const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
            handoffPixels[i + 0] = v;
            handoffPixels[i + 1] = v;
            handoffPixels[i + 2] = v;
            handoffPixels[i + 3] = -1.0f; // snow, weight 1
        }
    }
    TextureSpecification handoffSpec;
    handoffSpec.Width = kSize;
    handoffSpec.Height = kSize;
    handoffSpec.Format = ImageFormat::RGBA32F;
    handoffSpec.GenerateMips = false;
    auto handoffTexture = Texture2D::Create(handoffSpec);
    ASSERT_NE(handoffTexture, nullptr);
    handoffTexture->SetData(handoffPixels.GetData(), static_cast<u32>(handoffPixels.Num() * sizeof(f32)));
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));
    auto sssUbo = UniformBuffer::Create(sizeof(SSSUBOData), 14);

    const auto runChain = [&](f32 intensity) -> TArray64<u8>
    {
        TArray64<u8> rendered;
        RenderGraph graph;
        graph.SetTransientMaterializationEnabled(true);

        RGResourceDesc fbDesc;
        fbDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        fbDesc.Format = RGResourceFormat::RGBA8UNorm;
        fbDesc.Width = kSize;
        fbDesc.Height = kSize;
        FramebufferSpecification sceneSpec;
        sceneSpec.Width = kSize;
        sceneSpec.Height = kSize;
        sceneSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
        Ref<Framebuffer> sceneFramebuffer = Framebuffer::Create(sceneSpec);
        if (!sceneFramebuffer)
        {
            ADD_FAILURE() << "backed scene framebuffer creation failed";
            return rendered;
        }

        auto& blackboard = graph.GetBlackboard();
        blackboard.Scene.SceneColor =
            graph.DeclareTransientFramebuffer(ResourceNames::SceneColor, fbDesc, sceneFramebuffer);
        RGResourceDesc handoffDesc;
        handoffDesc.Kind = RGResourceHandle::Kind::Texture2D;
        handoffDesc.Format = RGResourceFormat::RGBA32Float;
        handoffDesc.Width = kSize;
        handoffDesc.Height = kSize;
        blackboard.Scene.SkinDiffuse =
            graph.ImportTextureHandle(ResourceNames::SceneSkinDiffuse, handoffTexture->GetRHIHandle(), handoffDesc);
        RGResourceDesc depthDesc;
        depthDesc.Kind = RGResourceHandle::Kind::Texture2D;
        depthDesc.Format = RGResourceFormat::RGBA8UNorm;
        depthDesc.Width = kSize;
        depthDesc.Height = kSize;
        blackboard.Scene.SceneDepthAttachment =
            graph.ImportTextureHandle(ResourceNames::SceneDepthAttachment, depthTexture->GetRHIHandle(), depthDesc);
        blackboard.Scene.DiffusionDepthSnapshot = graph.DeclareTransientTexture("DiffusionDepthSnapshot", depthDesc);
        blackboard.Scene.DiffusionHandoffSnapshot = graph.DeclareTransientTexture("DiffusionHandoffSnapshot", handoffDesc);

        auto producer = Ref<PatternProducerPass>::Create(
            edgeInput, blitShader, std::string(ResourceNames::SceneColor),
            std::string(ResourceNames::SceneColorTexture),
            [](FrameBlackboard& board) -> RGFramebufferHandle&
            { return board.Scene.SceneColor; });

        auto sss = Ref<SSSRenderPass>::Create();
        FramebufferSpecification initSpec;
        initSpec.Width = kSize;
        initSpec.Height = kSize;
        initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
        sss->Init(initSpec);
        SnowSettings snow;
        snow.Enabled = true;
        snow.SSSBlurEnabled = true;
        snow.SSSBlurRadius = 8.0f;
        snow.SSSBlurFalloff = 0.0f;
        snow.SSSIntensity = intensity;
        sss->SetSettings(snow);
        sss->SetSSSUBO(sssUbo, nullptr);

        graph.AddNode(producer);
        graph.AddNode(Ref<SceneAttachmentSnapshotPass>::Create(nullptr, SceneAttachmentSnapshotPass::Attachment::DiffusionDepth));
        graph.AddNode(Ref<SceneAttachmentSnapshotPass>::Create(nullptr, SceneAttachmentSnapshotPass::Attachment::DiffusionHandoff));
        graph.AddNode(sss);
        graph.SetFinalPass("SSSPass");
        graph.BuildFrameGraph();

        SubmitFrame(
            [&]()
            {
                graph.Execute();
                auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
                RHI::Barrier toSampled{};
                toSampled.Resource = sceneFramebuffer->GetColorAttachmentHandle(0);
                toSampled.Before = RHI::Access::ColorAttachmentWrite;
                toSampled.After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
            });

        EXPECT_TRUE(producer->DidDraw) << "the producer pass early-returned";
        EXPECT_TRUE(sss->GetTarget()) << "the blur early-returned (input/shader guard)";
        for (const auto& failure : graph.GetResolveFailures())
        {
            ADD_FAILURE() << "resolve failure pass='" << failure.PassName.ToView() << "' reason='"
                          << failure.Reason.ToView() << "' x" << failure.Count;
        }
        auto& vkApi = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
        EXPECT_EQ(vkApi.GetPreparedDrawsThisRecording(), 2u) << "expected the producer's draw and the blur's";
        EXPECT_EQ(vkApi.GetDroppedDrawsThisRecording(), 0u) << "a draw dropped silently";

        auto* vkScene = static_cast<VulkanFramebuffer*>(sceneFramebuffer.Raw());
        if (vkScene->GetColorAttachmentImage(0) == nullptr || !vkScene->GetColorAttachmentImage(0)->GetData(rendered, 0))
            ADD_FAILURE() << "scene colour readback failed";
        return rendered;
    };

    const auto redAt = [kSize](const TArray64<u8>& img, u32 x, u32 y)
    { return static_cast<int>(img[(static_cast<sizet>(y) * kSize + x) * 4]); };

    const auto none = runChain(0.0f);
    ASSERT_EQ(none.Num(), static_cast<sizet>(kSize) * kSize * 4);
    EXPECT_LE(redAt(none, 94, 64), 5) << "strength 0: the blur must add nothing to the black side";
    EXPECT_GE(redAt(none, 98, 64), 250) << "strength 0: the blur must take nothing from the white side";

    const auto full = runChain(1.0f);
    ASSERT_EQ(full.Num(), static_cast<sizet>(kSize) * kSize * 4);
    const int softened = redAt(full, 94, 64);
    EXPECT_GT(softened, 25) << "the blurred diffuse half must leak white across the edge (~56 expected)";
    EXPECT_LT(softened, 120) << "the leak must stay a partial mix, not full white";
    EXPECT_LE(redAt(full, 34, 64), 5) << "far field must stay black: the blur is a local kernel, not a wash";
}

TEST_F(VulkanPassSuite, AoApplyModulatesSceneColorByTheAoBuffer)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    // The apply formula is sceneColor * mix(1, ao, intensity): with a
    // UNIFORM AO stand-in the bilateral upsample's weights cancel and ao is
    // the stand-in value itself, so the contract is exact arithmetic.
    // Two-sided: white AO (1.0) => passthrough; mid-gray AO (0.502) at
    // intensity 1 => the gray input halves. Real projection matrices keep
    // linearizeDepth finite (uniform depth 0 => CameraNear).
    auto grayInput = MakeSolidTexture(kSize, 128, 128, 128, 255);
    ASSERT_NE(grayInput, nullptr);
    auto depthTexture = MakeSolidTexture(kSize, 0, 0, 0, 255);
    ASSERT_NE(depthTexture, nullptr);
    auto aoWhite = MakeSolidTexture(kSize, 255, 255, 255, 255);
    ASSERT_NE(aoWhite, nullptr);
    auto aoGray = MakeSolidTexture(kSize, 128, 128, 128, 255);
    ASSERT_NE(aoGray, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));
    auto ssaoUbo = UniformBuffer::Create(sizeof(SSAOUBOData), 9);
    SSAOUBOData ssaoData{};
    ssaoData.Intensity = 1.0f;
    ssaoData.DebugView = 0;
    ssaoData.ScreenWidth = static_cast<i32>(kSize);
    ssaoData.ScreenHeight = static_cast<i32>(kSize);
    ssaoData.Projection = glm::perspectiveRH_NO(glm::radians(90.0f), 1.0f, 0.1f, 100.0f);
    ssaoData.InverseProjection = glm::inverse(ssaoData.Projection);
    ssaoUbo->SetData(&ssaoData, sizeof(ssaoData));

    Ref<Texture2D> currentAO; // per-chain AO stand-in, read by m_ExtraSetup
    m_ExtraSetup = [&](RenderGraph& graph, FrameBlackboard& blackboard)
    {
        RGResourceDesc auxDesc;
        auxDesc.Kind = RGResourceHandle::Kind::Texture2D;
        auxDesc.Format = RGResourceFormat::RGBA8UNorm;
        auxDesc.Width = kSize;
        auxDesc.Height = kSize;
        blackboard.AO.AOBuffer =
            graph.ImportTextureHandle(ResourceNames::AOBuffer, currentAO->GetRHIHandle(), auxDesc);
        blackboard.Scene.SceneDepth =
            graph.ImportTextureHandle(ResourceNames::SceneDepth, depthTexture->GetRHIHandle(), auxDesc);
    };

    const auto runChain = [&](const Ref<Texture2D>& aoTexture) -> TArray64<u8>
    {
        currentAO = aoTexture;

        auto aoApply = Ref<AOApplyRenderPass>::Create();
        FramebufferSpecification initSpec;
        initSpec.Width = kSize;
        initSpec.Height = kSize;
        initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
        aoApply->Init(initSpec);
        aoApply->SetEnabled(true);
        aoApply->SetSSAOUBO(ssaoUbo); // exercises the pass's own rebind path

        // AOApply reads the SceneColor family, so redirect the producer there.
        auto producer = Ref<PatternProducerPass>::Create(
            grayInput, blitShader, std::string(ResourceNames::SceneColor),
            std::string(ResourceNames::SceneColorTexture),
            [](FrameBlackboard& blackboard) -> RGFramebufferHandle&
            { return blackboard.Scene.SceneColor; });
        return RunSinglePassChain(kSize, producer, aoApply, "AOApplyPass", ResourceNames::AOApplyColor,
                                  [](FrameBlackboard& blackboard, RGFramebufferHandle handle)
                                  { blackboard.Post.AOApplyColor = handle; });
    };

    const auto redAt = [kSize](const TArray64<u8>& img, u32 x, u32 y)
    { return static_cast<int>(img[(static_cast<sizet>(y) * kSize + x) * 4]); };

    const auto unoccluded = runChain(aoWhite);
    ASSERT_EQ(unoccluded.Num(), static_cast<sizet>(kSize) * kSize * 4);
    for (const auto& [x, y] : { std::pair<u32, u32>{ 64, 64 }, { 8, 120 } })
    {
        const int v = redAt(unoccluded, x, y);
        EXPECT_GE(v, 124) << "white AO must pass the gray input through at (" << x << "," << y << ")";
        EXPECT_LE(v, 132) << "white AO must pass the gray input through at (" << x << "," << y << ")";
    }

    const auto occluded = runChain(aoGray);
    ASSERT_EQ(occluded.Num(), static_cast<sizet>(kSize) * kSize * 4);
    for (const auto& [x, y] : { std::pair<u32, u32>{ 64, 64 }, { 8, 120 } })
    {
        const int v = redAt(occluded, x, y);
        EXPECT_GE(v, 56) << "mid-gray AO must darken proportionally (~64) at (" << x << "," << y << ")";
        EXPECT_LE(v, 72) << "mid-gray AO must darken proportionally (~64) at (" << x << "," << y << ")";
    }

    m_ExtraSetup = nullptr;
}

TEST_F(VulkanPassSuite, ContactShadowDarkensTheContactRegionOnlyWithIntensity)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    // A genuine occluder, in buffer space (row 0 = uv.y 0 — the harness is
    // row-identity end to end, pinned by the FXAA golden): a FAR wall on
    // rows < 64 (depth byte 128 -> view z -0.2006 under the 90-degree
    // perspective below) and a NEARER wall on rows >= 64 (byte 64 -> view z
    // -0.1335), frontal oct(0,0)=+Z normals everywhere, and a toward-light
    // direction tilted up (0, .707, .707) so NdotL = 0.707 passes the
    // form-shadow gate. A receiver just below the boundary (row 58) marches
    // up toward the light and crosses the near wall's screen region while
    // still ~0.02-0.05 view units BEHIND it (< thickness 0.2) => occluded
    // at traveled ~0.026 of maxDist 0.5 => occlusion = distFade^2 ~ 0.90.
    // A receiver far below (row 8) rises toward the camera (light Z) faster
    // than its projected point enters the near band, so by the crossing its
    // ray is well IN FRONT of the wall (delta < 0) => never occluded. The
    // shadow is therefore local to the contact — the pass's defining
    // property — and the intensity lever makes the contract two-sided.
    auto grayInput = MakeSolidTexture(kSize, 128, 128, 128, 255);
    ASSERT_NE(grayInput, nullptr);
    auto depthTexture = MakeHorizontalSplitTexture(kSize, 64, { 128, 128, 128, 255 }, { 64, 64, 64, 255 });
    ASSERT_NE(depthTexture, nullptr);
    auto normalTexture = MakeSolidTexture(kSize, 0, 0, 0, 255); // oct(0,0) -> +Z world normal
    ASSERT_NE(normalTexture, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));
    auto csUbo = UniformBuffer::Create(sizeof(ContactShadowUBOData), 41);

    m_ExtraSetup = [&](RenderGraph& graph, FrameBlackboard& blackboard)
    {
        RGResourceDesc auxDesc;
        auxDesc.Kind = RGResourceHandle::Kind::Texture2D;
        auxDesc.Format = RGResourceFormat::RGBA8UNorm;
        auxDesc.Width = kSize;
        auxDesc.Height = kSize;
        blackboard.Scene.SceneDepth =
            graph.ImportTextureHandle(ResourceNames::SceneDepth, depthTexture->GetRHIHandle(), auxDesc);
        blackboard.GBuffer.GBufferNormal =
            graph.ImportTextureHandle(ResourceNames::GBufferNormal, normalTexture->GetRHIHandle(), auxDesc);
    };

    // Since issue #1336 the post pass no longer darkens the frame: the contact
    // shadow is visibility for the SUN, applied inside DeferredLighting's loop,
    // and this pass draws only ContactShadowDebugView — the visibility factor as
    // greyscale, from the SAME march (include/ContactShadowCommon.glsl) the
    // lighting pass evaluates. So the march is checked through the debug view,
    // and the production arm (debug off) must pass the colour through untouched.
    const auto runChain = [&](f32 intensity, bool debugView) -> TArray64<u8>
    {
        ContactShadowUBOData csData{};
        csData.Projection = glm::perspectiveRH_NO(glm::radians(90.0f), 1.0f, 0.1f, 100.0f);
        csData.InverseProjection = glm::inverse(csData.Projection);
        csData.View = glm::mat4(1.0f);
        csData.LightDirection = glm::vec4(0.0f, 0.70710678f, 0.70710678f, 1.0f);
        // maxSteps 64 x stride 0.004 = 0.256 view-units reach; thickness 0.2
        // comfortably brackets the 0.067 wall separation.
        csData.RayParams = glm::vec4(64.0f, 0.5f, 0.2f, 0.004f);
        csData.ShadeParams = glm::vec4(intensity, 0.0f, 0.0f, 0.0f); // no edge fade, no bias
        csData.ScreenParams = glm::vec4(static_cast<f32>(kSize), static_cast<f32>(kSize),
                                        1.0f / static_cast<f32>(kSize), 1.0f / static_cast<f32>(kSize));
        csData.Flags = glm::vec4(debugView ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
        csUbo->SetData(&csData, sizeof(csData));

        auto contactShadow = Ref<ContactShadowRenderPass>::Create();
        FramebufferSpecification initSpec;
        initSpec.Width = kSize;
        initSpec.Height = kSize;
        initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
        contactShadow->Init(initSpec);
        contactShadow->SetEnabled(true);
        contactShadow->SetContactShadowUBO(csUbo);

        auto producer = Ref<PatternProducerPass>::Create(
            grayInput, blitShader, std::string(ResourceNames::SceneColor),
            std::string(ResourceNames::SceneColorTexture),
            [](FrameBlackboard& blackboard) -> RGFramebufferHandle&
            { return blackboard.Scene.SceneColor; });
        return RunSinglePassChain(kSize, producer, contactShadow, "ContactShadowPass",
                                  ResourceNames::ContactShadowColor,
                                  [](FrameBlackboard& blackboard, RGFramebufferHandle handle)
                                  { blackboard.Post.ContactShadowColor = handle; });
    };

    const auto redAt = [kSize](const TArray64<u8>& img, u32 x, u32 y)
    { return static_cast<int>(img[(static_cast<sizet>(y) * kSize + x) * 4]); };

    // Debug view, intensity 0: the march still finds the occluder, but the
    // visibility is 1 everywhere — white.
    const auto zeroIntensity = runChain(0.0f, true);
    ASSERT_EQ(zeroIntensity.Num(), static_cast<sizet>(kSize) * kSize * 4);
    EXPECT_GE(redAt(zeroIntensity, 64, 58), 245) << "intensity 0 must leave the contact pixel fully visible";
    EXPECT_GE(redAt(zeroIntensity, 64, 8), 245) << "intensity 0 must leave the far receiver fully visible";

    // Debug view, intensity 1: occlusion ~0.90 -> visibility ~0.10 -> the
    // contact pixel reads ~26, while the far receiver stays fully visible.
    const auto fullIntensity = runChain(1.0f, true);
    ASSERT_EQ(fullIntensity.Num(), static_cast<sizet>(kSize) * kSize * 4);
    EXPECT_LE(redAt(fullIntensity, 64, 58), 70) << "the contact pixel must be occluded under the near wall";
    EXPECT_GE(redAt(fullIntensity, 64, 8), 245) << "the far receiver must stay visible (no occluder crossing)";

    // Production arm: the pass must NOT darken the composed colour any more —
    // not even at full intensity on the contact pixel (issue #1336).
    const auto production = runChain(1.0f, false);
    ASSERT_EQ(production.Num(), static_cast<sizet>(kSize) * kSize * 4);
    EXPECT_GE(redAt(production, 64, 58), 120) << "the post pass darkened the frame; the sun's contact shadow "
                                                 "belongs inside DeferredLighting, not on the composed colour";
    EXPECT_LE(redAt(production, 64, 58), 136);

    m_ExtraSetup = nullptr;
}

TEST_F(VulkanPassSuite, SsgiAddsGatheredBounceLightOnlyWithIntensity)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    // Same two-wall geometry as the contact-shadow tenant (near wall on
    // rows >= 64), but the light transport runs the other way: the receiver
    // at row 58 casts a cosine hemisphere around its +Z view normal, and
    // the rays whose azimuth points up cross into the near wall's screen
    // band ~0.05-0.07 view units behind it (< thickness) => hits that
    // gather the upstream colour THERE. The colour split is deliberately at
    // row 60 (below the depth split at 64) so every gather lands on solid
    // white radiance while the receiver's own base stays dark gray — the
    // added bounce is then unambiguous: base 32 + albedo * mean(hits) with
    // several of the 16 rays hitting. Intensity is the two-sided lever
    // (0 => base exactly; 1 => the contact region visibly brightens).
    auto radianceInput = MakeHorizontalSplitTexture(kSize, 60, { 32, 32, 32, 255 }, { 255, 255, 255, 255 });
    ASSERT_NE(radianceInput, nullptr);
    auto depthTexture = MakeHorizontalSplitTexture(kSize, 64, { 128, 128, 128, 255 }, { 64, 64, 64, 255 });
    ASSERT_NE(depthTexture, nullptr);
    auto normalTexture = MakeSolidTexture(kSize, 0, 0, 0, 255); // oct(0,0) -> +Z world normal
    ASSERT_NE(normalTexture, nullptr);
    auto albedoTexture = MakeSolidTexture(kSize, 255, 255, 255, 255);
    ASSERT_NE(albedoTexture, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));
    auto ssgiUbo = UniformBuffer::Create(sizeof(SSGIUBOData), 40);

    m_ExtraSetup = [&](RenderGraph& graph, FrameBlackboard& blackboard)
    {
        RGResourceDesc auxDesc;
        auxDesc.Kind = RGResourceHandle::Kind::Texture2D;
        auxDesc.Format = RGResourceFormat::RGBA8UNorm;
        auxDesc.Width = kSize;
        auxDesc.Height = kSize;
        blackboard.Scene.SceneDepth =
            graph.ImportTextureHandle(ResourceNames::SceneDepth, depthTexture->GetRHIHandle(), auxDesc);
        blackboard.GBuffer.GBufferNormal =
            graph.ImportTextureHandle(ResourceNames::GBufferNormal, normalTexture->GetRHIHandle(), auxDesc);
        blackboard.GBuffer.GBufferAlbedo =
            graph.ImportTextureHandle(ResourceNames::GBufferAlbedo, albedoTexture->GetRHIHandle(), auxDesc);

        // The denoiser chain's scratch, which the pass has needed since #902
        // (signal + resolved) and #708 (pre-blurred + denoised). The pass bails
        // (loudly) without any of them, so declaring them is not optional
        // scaffolding — it is the pass's contract. RGBA16F, not the RGBA8UNorm
        // the stand-in inputs use: alpha carries the view depth every geometry
        // test in the chain reconstructs its positions from.
        // THE TRACE BAND, not kSize. Production defaults SSGIHalfResolution to
        // true, so the whole chain is allocated at rounded-up half resolution
        // and only the composite draw runs at the scene band. Declaring these
        // at kSize would make the six-draw assertion below pass while covering
        // a configuration the engine never ships, and would never exercise the
        // guided upscale — the one stage whose whole job is crossing between
        // the two bands. Same `(n + 1) / 2` rounding as PopulateBlackboard.
        constexpr u32 kTraceSize = (kSize + 1u) / 2u;

        RGResourceDesc signalDesc;
        signalDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        signalDesc.Format = RGResourceFormat::RGBA16Float;
        signalDesc.Width = kTraceSize;
        signalDesc.Height = kTraceSize;
        signalDesc.DebugName = std::string(ResourceNames::SSGISignal);
        // Two attachments: the signal, and the trace-band guide plane (#708)
        // whose normal and roughness weight every later stage's taps.
        signalDesc.Attachments = {
            RGResourceFormat::RGBA16Float,
            RGResourceFormat::RGBA16Float,
        };
        blackboard.Scratch.SSGISignal =
            graph.DeclareTransientFramebuffer(ResourceNames::SSGISignal, signalDesc);
        // The pre-blur and post-blur outputs are single-attachment.
        signalDesc.Attachments.Reset();
        signalDesc.DebugName = std::string(ResourceNames::SSGIPreBlurred);
        blackboard.Scratch.SSGIPreBlurred =
            graph.DeclareTransientFramebuffer(ResourceNames::SSGIPreBlurred, signalDesc);
        signalDesc.DebugName = std::string(ResourceNames::SSGIDenoised);
        blackboard.Scratch.SSGIDenoised =
            graph.DeclareTransientFramebuffer(ResourceNames::SSGIDenoised, signalDesc);

        // SSGIResolved needs ALL FIVE, matching what PopulateBlackboard declares:
        // the resolve shader writes resolved colour plus two moment planes and
        // two diagnostic planes, and since #708 the post-blur READS attachments
        // 1 and 2 for the variance and history length that drive its radius.
        // Declaring one attachment here used to be harmless because nothing read
        // the rest; now it asserts, which is the harness catching a real
        // divergence from production rather than a test-only detail.
        signalDesc.Attachments = {
            RGResourceFormat::RGBA16Float,
            RGResourceFormat::RGBA16Float,
            RGResourceFormat::RGBA16Float,
            RGResourceFormat::RGBA16Float,
            RGResourceFormat::RGBA16Float,
        };
        signalDesc.DebugName = std::string(ResourceNames::SSGIResolved);
        blackboard.Scratch.SSGIResolved =
            graph.DeclareTransientFramebuffer(ResourceNames::SSGIResolved, signalDesc);
    };

    const auto runChain = [&](f32 intensity) -> TArray64<u8>
    {
        SSGIUBOData ssgiData{};
        ssgiData.Projection = glm::perspectiveRH_NO(glm::radians(90.0f), 1.0f, 0.1f, 100.0f);
        ssgiData.InverseProjection = glm::inverse(ssgiData.Projection);
        ssgiData.View = glm::mat4(1.0f);
        ssgiData.RayParams = glm::vec4(64.0f, 1.0f, 0.2f, 0.004f);      // generous maxDist keeps distFade ~1
        ssgiData.ShadeParams = glm::vec4(intensity, 16.0f, 0.0f, 0.0f); // 16 rays, no edge fade
        ssgiData.ScreenParams = glm::vec4(static_cast<f32>(kSize), static_cast<f32>(kSize),
                                          1.0f / static_cast<f32>(kSize), 1.0f / static_cast<f32>(kSize));
        ssgiData.Flags = glm::vec4(0.0f);
        ssgiUbo->SetData(&ssgiData, sizeof(ssgiData));

        auto ssgi = Ref<SSGIRenderPass>::Create();
        FramebufferSpecification initSpec;
        initSpec.Width = kSize;
        initSpec.Height = kSize;
        initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
        ssgi->Init(initSpec);
        ssgi->SetEnabled(true);
        ssgi->SetSSGIUBO(ssgiUbo);

        auto producer = Ref<PatternProducerPass>::Create(
            radianceInput, blitShader, std::string(ResourceNames::SceneColor),
            std::string(ResourceNames::SceneColorTexture),
            [](FrameBlackboard& blackboard) -> RGFramebufferHandle&
            { return blackboard.Scene.SceneColor; });
        // 6 = the producer's draw plus SSGI's five (signal, pre-blur, resolve,
        // post-blur, composite+upscale) — issue #708 added the two spatial
        // stages, and both run because the default radii are non-zero.
        return RunSinglePassChain(kSize, producer, ssgi, "SSGIPass", ResourceNames::SSGIColor, [](FrameBlackboard& blackboard, RGFramebufferHandle handle)
                                  { blackboard.Post.SSGIColor = handle; }, 6u);
    };

    const auto redAt = [kSize](const TArray64<u8>& img, u32 x, u32 y)
    { return static_cast<int>(img[(static_cast<sizet>(y) * kSize + x) * 4]); };

    const auto zeroIntensity = runChain(0.0f);
    ASSERT_EQ(zeroIntensity.Num(), static_cast<sizet>(kSize) * kSize * 4);
    const int base = redAt(zeroIntensity, 64, 58);
    EXPECT_GE(base, 29) << "intensity 0 must reduce to the passthrough base colour";
    EXPECT_LE(base, 35) << "intensity 0 must reduce to the passthrough base colour";

    const auto fullIntensity = runChain(1.0f);
    ASSERT_EQ(fullIntensity.Num(), static_cast<sizet>(kSize) * kSize * 4);
    const int lit = redAt(fullIntensity, 64, 58);
    EXPECT_GE(lit, base + 25) << "hemisphere rays crossing into the near wall must gather its white radiance";

    m_ExtraSetup = nullptr;
}

TEST_F(VulkanPassSuite, MotionBlurSmearsAlongTheVelocityAndPassesThroughAtZero)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    // The shader reads velocity as RAW .rg floats (per-pixel path taken
    // because the params UBO's hasVelocity flag is 1 and depth < 1), so an
    // RGBA8 stand-in can express it: byte 51 = 0.2 uv, scaled by
    // MotionBlurStrength 0.5 => a 0.1-uv (12.8 px) sample spread along +x,
    // t in [-0.5, 0.5]. Two-sided: zero velocity => every tap lands on the
    // same texel => the hard edge at x=96 survives; 0.2 velocity => pixel
    // 94's 8 taps span x~90..101, mixing both sides (~3/8 white ~ 96).
    // The camera-only matrices at binding 8 are bound but unused on this
    // path (identity); binding them anyway follows the fixture rule of
    // binding every UBO the shader declares.
    auto edgeInput = MakeVerticalEdgeTexture(kSize, 96);
    ASSERT_NE(edgeInput, nullptr);
    auto depthTexture = MakeSolidTexture(kSize, 0, 0, 0, 255); // depth 0 < 1 -> velocity path
    ASSERT_NE(depthTexture, nullptr);
    auto velocityZero = MakeSolidTexture(kSize, 0, 0, 0, 255);
    ASSERT_NE(velocityZero, nullptr);
    auto velocityRight = MakeSolidTexture(kSize, 51, 0, 0, 255); // .r = 0.2 uv toward +x
    ASSERT_NE(velocityRight, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));
    PostProcessUBOData uboData{};
    uboData.MotionBlurStrength = 0.5f;
    uboData.MotionBlurSamples = 8;
    uboData.InverseScreenWidth = 1.0f / static_cast<f32>(kSize);
    uboData.InverseScreenHeight = 1.0f / static_cast<f32>(kSize);
    auto postProcessUbo = UniformBuffer::Create(sizeof(PostProcessUBOData), 7);
    postProcessUbo->SetData(&uboData, sizeof(uboData));
    MotionBlurUBOData matricesData{}; // identity — unused on the velocity path
    auto motionBlurUbo = UniformBuffer::Create(sizeof(MotionBlurUBOData), 8);
    motionBlurUbo->SetData(&matricesData, sizeof(matricesData));

    Ref<Texture2D> currentVelocity; // per-chain stand-in, read by m_ExtraSetup
    m_ExtraSetup = [&](RenderGraph& graph, FrameBlackboard& blackboard)
    {
        RGResourceDesc auxDesc;
        auxDesc.Kind = RGResourceHandle::Kind::Texture2D;
        auxDesc.Format = RGResourceFormat::RGBA8UNorm;
        auxDesc.Width = kSize;
        auxDesc.Height = kSize;
        blackboard.Scene.SceneDepth =
            graph.ImportTextureHandle(ResourceNames::SceneDepth, depthTexture->GetRHIHandle(), auxDesc);
        // Motion blur reads SceneVelocity, every surface's motion (#1552).
        blackboard.Scene.SceneVelocity =
            graph.ImportTextureHandle(ResourceNames::Velocity, currentVelocity->GetRHIHandle(), auxDesc);
    };

    const auto runChain = [&](const Ref<Texture2D>& velocityTexture) -> TArray64<u8>
    {
        currentVelocity = velocityTexture;

        auto motionBlur = Ref<MotionBlurRenderPass>::Create();
        FramebufferSpecification initSpec;
        initSpec.Width = kSize;
        initSpec.Height = kSize;
        initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
        motionBlur->Init(initSpec); // creates the pass-owned params UBO (binding 42)
        motionBlur->SetEnabled(true);
        motionBlur->SetPostProcessUBO(postProcessUbo);
        motionBlur->SetMotionBlurUBO(motionBlurUbo);

        // MotionBlur's ladder ends at PostProcessColor — the producer default.
        auto producer = Ref<PatternProducerPass>::Create(edgeInput, blitShader);
        return RunSinglePassChain(kSize, producer, motionBlur, "MotionBlurPass",
                                  ResourceNames::MotionBlurColor,
                                  [](FrameBlackboard& blackboard, RGFramebufferHandle handle)
                                  { blackboard.Post.MotionBlurColor = handle; });
    };

    const auto redAt = [kSize](const TArray64<u8>& img, u32 x, u32 y)
    { return static_cast<int>(img[(static_cast<sizet>(y) * kSize + x) * 4]); };

    const auto still = runChain(velocityZero);
    ASSERT_EQ(still.Num(), static_cast<sizet>(kSize) * kSize * 4);
    EXPECT_LE(redAt(still, 94, 64), 5) << "zero velocity: the black side must stay black";
    EXPECT_GE(redAt(still, 98, 64), 250) << "zero velocity: the white side must stay white";

    const auto moving = runChain(velocityRight);
    ASSERT_EQ(moving.Num(), static_cast<sizet>(kSize) * kSize * 4);
    const int smearedBlackSide = redAt(moving, 94, 64);
    EXPECT_GT(smearedBlackSide, 40) << "moving: taps across the edge must brighten the black side (~96)";
    EXPECT_LT(smearedBlackSide, 170) << "moving: the mix must stay partial";
    const int smearedWhiteSide = redAt(moving, 98, 64);
    EXPECT_GT(smearedWhiteSide, 140) << "moving: the white side keeps a white majority (~200)";
    EXPECT_LT(smearedWhiteSide, 240) << "moving: the white side must have softened";
    EXPECT_LE(redAt(moving, 32, 64), 5) << "far field: all taps stay on the black side";

    m_ExtraSetup = nullptr;
}

TEST_F(VulkanPassSuite, PrecipitationPassesThePatternThroughAtZeroIntensity)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    // Passthrough floor, documented: the pass's two visual levers both sit
    // outside the graph. (a) The engine-global PrecipitationUBO (binding
    // 18) is owned by PrecipitationSystem, which is never initialised
    // headlessly — Execute null-checks the global and merely SKIPS the bind,
    // so this test binds its own all-zero UBO@18 to make the streak gate a
    // deterministic 0 rather than a null-address read. (b) The pass-owned
    // screen UBO (binding 19) is refilled inside Execute from
    // ScreenSpacePrecipitation statics — zero streak intensity and inactive
    // lens impacts headlessly, not overridable from outside without driving
    // the CPU weather sim (spawning lens impacts / gust streaks through
    // ScreenSpacePrecipitation::Update). With both zero the shader adds
    // nothing and forces alpha to 1, so the hard-edge pattern must survive
    // exactly; the shared harness contracts (2 draws, zero resolve
    // failures, zero validation errors) carry the machinery proof.
    ScreenSpacePrecipitation::Reset(); // full-suite hygiene: drop any stale lens impacts

    const std::vector<f32> pattern = MakeHardEdgePattern(kSize);
    TArray64<u8> patternRgba8(static_cast<sizet>(kSize) * kSize * 4);
    for (sizet i = 0; i < patternRgba8.Num(); ++i)
        patternRgba8[i] = static_cast<u8>(std::lround(std::clamp(pattern[i], 0.0f, 1.0f) * 255.0f));
    TextureSpecification patternSpec;
    patternSpec.Width = kSize;
    patternSpec.Height = kSize;
    patternSpec.Format = ImageFormat::RGBA8;
    patternSpec.GenerateMips = false;
    auto patternTexture = Texture2D::Create(patternSpec);
    ASSERT_NE(patternTexture, nullptr);
    patternTexture->SetData(patternRgba8.GetData(), static_cast<u32>(patternRgba8.Num()));

    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));
    PrecipitationUBOData precipData{};
    precipData.IntensityAndScreenFX = glm::vec4(0.0f);
    precipData.LensParams = glm::vec4(0.0f);        // .w = enabled -> off
    precipData.ScreenWindAndTime = glm::vec4(0.0f); // .w = streaksEnabled -> off
    precipData.ParticleColor = glm::vec4(0.0f);
    precipData.TypeParams = glm::vec4(0.0f);
    auto precipUbo = UniformBuffer::Create(sizeof(PrecipitationUBOData), 18);
    precipUbo->SetData(&precipData, sizeof(precipData));

    auto precipitation = Ref<PrecipitationRenderPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    precipitation->Init(initSpec); // creates the pass-owned screen UBO (binding 19)
    precipitation->SetEnabled(true);

    // Precipitation's ladder ends at PostProcessColor — the producer default.
    auto producer = Ref<PatternProducerPass>::Create(patternTexture, blitShader);
    const auto rendered = RunSinglePassChain(kSize, producer, precipitation, "PrecipitationPass",
                                             ResourceNames::PrecipitationColor,
                                             [](FrameBlackboard& blackboard, RGFramebufferHandle handle)
                                             { blackboard.Post.PrecipitationColor = handle; });
    ASSERT_EQ(rendered.Num(), patternRgba8.Num());

    u32 maxDiff = 0;
    for (sizet i = 0; i < rendered.Num(); i += 4)
    {
        for (sizet c = 0; c < 3; ++c)
        {
            const u32 diff = static_cast<u32>(
                std::abs(static_cast<int>(rendered[i + c]) - static_cast<int>(patternRgba8[i + c])));
            maxDiff = std::max(maxDiff, diff);
        }
    }
    EXPECT_LE(maxDiff, 2u) << "zero-intensity precipitation must pass the pattern through";
    EXPECT_EQ(static_cast<int>(rendered[3]), 255) << "the pass writes alpha 1";
}

// =============================================================================
// Compute-centric tenants — the compute-driven passes (#691).
// =============================================================================

// ToneMap: the mixed pass — auto-exposure metering computes (histogram +
// average) feeding a persistent ExposureState SSBO@20 the fullscreen draw
// reads. Three chains over the same producer shape:
//   A) manual identity: operator 0 (clamp) x Exposure 1 x Gamma 1 x Dither 0
//      must pass mid-gray through byte-exact;
//   B) manual Exposure 2 doubles a quarter-gray to mid-gray — exact
//      arithmetic, so a tone map that ignores exposure fails;
//   C) auto-exposure ON runs BOTH compute dispatches (histogram bins the
//      128x128 metered grid, average reduces + writes the exposure) and the
//      draw must consume the METERED exposure: for a uniform 0.502 field the
//      Lagarde EV100 chain gives exposure = 1/(9.6 * ~0.502) ~ 0.21, so the
//      output lands at ~27/255 — far from both the manual-1.0 result (128,
//      the "metering never ran / sentinel still -1" failure mode) and from
//      black. Dt = 0 makes the adaptation snap (state[1] starts 0), so the
//      value is deterministic up to one histogram bin of quantisation.
// =============================================================================
TEST_F(VulkanPassSuite, ToneMapAppliesManualExposureAndMetersAutoExposure)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    auto midGray = MakeSolidTexture(kSize, 128, 128, 128, 255);
    ASSERT_NE(midGray, nullptr);
    auto quarterGray = MakeSolidTexture(kSize, 64, 64, 64, 255);
    ASSERT_NE(quarterGray, nullptr);
    // Depth stand-in: the underwater fog stage is disabled (Flags.x = 0), but
    // binding the declared slot keeps the fixture on the bind-everything rule
    // and exercises the pass's depth bind + slot-clear path.
    auto depthTexture = MakeSolidTexture(kSize, 0, 0, 0, 255);
    ASSERT_NE(depthTexture, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));
    auto postProcessUbo = UniformBuffer::Create(sizeof(PostProcessUBOData), 7);
    // Underwater fog block (binding 37): zeroed Flags disable the stage.
    UnderwaterFogUBOData underwaterData{};
    underwaterData.Flags = glm::vec4(0.0f);
    auto underwaterUbo = UniformBuffer::Create(sizeof(UnderwaterFogUBOData), 37);
    underwaterUbo->SetData(&underwaterData, sizeof(underwaterData));

    m_ExtraSetup = [&](RenderGraph& graph, FrameBlackboard& blackboard)
    {
        RGResourceDesc depthDesc;
        depthDesc.Kind = RGResourceHandle::Kind::Texture2D;
        depthDesc.Format = RGResourceFormat::RGBA8UNorm;
        depthDesc.Width = kSize;
        depthDesc.Height = kSize;
        blackboard.Scene.SceneDepth =
            graph.ImportTextureHandle(ResourceNames::SceneDepth, depthTexture->GetRHIHandle(), depthDesc);
    };

    const auto runChain = [&](const Ref<Texture2D>& input, f32 exposure, bool autoExposure) -> TArray64<u8>
    {
        PostProcessUBOData uboData{};
        uboData.TonemapOperator = 0; // TONEMAP_NONE: clamp only
        uboData.Exposure = exposure;
        uboData.Gamma = 1.0f;
        uboData.DitherAmplitude = 0.0f;
        uboData.InverseScreenWidth = 1.0f / static_cast<f32>(kSize);
        uboData.InverseScreenHeight = 1.0f / static_cast<f32>(kSize);
        postProcessUbo->SetData(&uboData, sizeof(uboData));

        auto toneMap = Ref<ToneMapRenderPass>::Create();
        FramebufferSpecification initSpec;
        initSpec.Width = kSize;
        initSpec.Height = kSize;
        initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
        toneMap->Init(initSpec); // creates the persistent ExposureState SSBO@20 (sentinel -1 => manual)
        toneMap->SetPostProcessUBO(postProcessUbo);
        toneMap->SetUnderwaterFogUBO(underwaterUbo);

        AutoExposureFrameParams aeParams{};
        aeParams.Enabled = autoExposure;
        aeParams.DeltaTime = 0.0f; // adaptation snaps to the metered target (state[1] starts 0)
        aeParams.Compensation = 0.0f;
        aeParams.MinExposure = 0.05f;
        aeParams.MaxExposure = 16.0f;
        aeParams.LowPercentile = 0.0f; // untrimmed mean — the whole field sits in one bin anyway
        aeParams.HighPercentile = 1.0f;
        toneMap->SetAutoExposure(aeParams);

        auto producer = Ref<PatternProducerPass>::Create(input, blitShader);
        return RunSinglePassChain(kSize, producer, toneMap, "ToneMapPass", ResourceNames::ToneMapColor,
                                  [](FrameBlackboard& blackboard, RGFramebufferHandle handle)
                                  { blackboard.Post.ToneMapColor = handle; });
    };

    const auto redAt = [kSize](const TArray64<u8>& img, u32 x, u32 y)
    { return static_cast<int>(img[(static_cast<sizet>(y) * kSize + x) * 4]); };

    // A) identity: operator 0 / exposure 1 / gamma 1 passes mid-gray through.
    const auto identity = runChain(midGray, 1.0f, false);
    ASSERT_EQ(identity.Num(), static_cast<sizet>(kSize) * kSize * 4);
    for (const auto& [x, y] : { std::pair<u32, u32>{ 8, 8 }, { 64, 64 }, { 120, 120 } })
    {
        EXPECT_NEAR(redAt(identity, x, y), 128, 2) << "identity tone map must pass mid-gray through at ("
                                                   << x << "," << y << ")";
    }
    EXPECT_EQ(static_cast<int>(identity[3]), 255) << "the pass writes alpha 1";

    // B) manual exposure multiplies: 0.251 x 2 = 0.502.
    const auto doubled = runChain(quarterGray, 2.0f, false);
    ASSERT_EQ(doubled.Num(), static_cast<sizet>(kSize) * kSize * 4);
    EXPECT_NEAR(redAt(doubled, 64, 64), 128, 3) << "exposure 2 must double quarter-gray to mid-gray";

    // C) auto-exposure: the metered exposure (~0.21 for a uniform 0.502
    // field) must replace the manual 1.0 — the two dispatches actually ran
    // and the fragment consumed the SSBO they wrote.
    const auto metered = runChain(midGray, 1.0f, true);
    ASSERT_EQ(metered.Num(), static_cast<sizet>(kSize) * kSize * 4);
    const int meteredValue = redAt(metered, 64, 64);
    EXPECT_GE(meteredValue, 21) << "metered exposure must not crush to black";
    EXPECT_LE(meteredValue, 33) << "metered exposure ~1/(9.6 x 0.502) must dim mid-gray to ~27 "
                                   "(128 here means the metering computes never wrote the exposure SSBO)";

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), 0u);
    m_ExtraSetup = nullptr;
}

// =============================================================================
// ToneMap in an HDR output mode (#1353): the same pass with the PostProcessUBO
// display tail set to HDR10 (paper white 200, peak 600 nits). Gamma 1 and a UI
// white of 800 nits keep the composition below 1.0, so the chain's RGBA8
// readback can measure it. Analytic, against DisplayOutput.h's CPU twin:
//   A) a mid-grey field at exposure 1 is 100 nits, below the BT.2390 knee: the
//      curve is the identity and the output is 100/800;
//   B) exposure 4 puts 402 nits above the knee: the EETF's shoulder, which a
//      tone map still on its SDR operator would put at Reinhard's 0.8;
//   C) exposure 8 with the None operator clips at the 600-nit peak.
// =============================================================================
TEST_F(VulkanPassSuite, ToneMapHdrOutputMapsSceneNitsThroughTheBt2390Curve)
{
    constexpr u32 kSize = 64;
    VulkanFrameArena::Get().BeginFrame(0);

    auto midGray = MakeSolidTexture(kSize, 128, 128, 128, 255);
    ASSERT_NE(midGray, nullptr);
    auto depthTexture = MakeSolidTexture(kSize, 0, 0, 0, 255);
    ASSERT_NE(depthTexture, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));
    auto postProcessUbo = UniformBuffer::Create(sizeof(PostProcessUBOData), 7);
    UnderwaterFogUBOData underwaterData{};
    underwaterData.Flags = glm::vec4(0.0f);
    auto underwaterUbo = UniformBuffer::Create(sizeof(UnderwaterFogUBOData), 37);
    underwaterUbo->SetData(&underwaterData, sizeof(underwaterData));

    m_ExtraSetup = [&](RenderGraph& graph, FrameBlackboard& blackboard)
    {
        RGResourceDesc depthDesc;
        depthDesc.Kind = RGResourceHandle::Kind::Texture2D;
        depthDesc.Format = RGResourceFormat::RGBA8UNorm;
        depthDesc.Width = kSize;
        depthDesc.Height = kSize;
        blackboard.Scene.SceneDepth =
            graph.ImportTextureHandle(ResourceNames::SceneDepth, depthTexture->GetRHIHandle(), depthDesc);
    };

    DisplayMapping mapping;
    mapping.Mode = DisplayOutputMode::HDR10;
    mapping.PaperWhiteNits = 200.0f;
    mapping.UIWhiteNits = 800.0f;
    mapping.PeakNits = 600.0f;
    mapping.MinNits = 0.0f;

    const auto runChain = [&](f32 exposure, i32 op) -> TArray64<u8>
    {
        PostProcessUBOData uboData{};
        uboData.TonemapOperator = op;
        uboData.Exposure = exposure;
        uboData.Gamma = 1.0f;
        uboData.DitherAmplitude = 0.0f;
        uboData.InverseScreenWidth = 1.0f / static_cast<f32>(kSize);
        uboData.InverseScreenHeight = 1.0f / static_cast<f32>(kSize);
        uboData.DisplayMode = std::to_underlying(mapping.Mode);
        uboData.DisplayPaperWhiteNits = mapping.PaperWhiteNits;
        uboData.DisplayUIWhiteNits = mapping.UIWhiteNits;
        uboData.DisplayPeakNits = mapping.PeakNits;
        uboData.DisplayMinNits = mapping.MinNits;
        postProcessUbo->SetData(&uboData, sizeof(uboData));

        auto toneMap = Ref<ToneMapRenderPass>::Create();
        FramebufferSpecification initSpec;
        initSpec.Width = kSize;
        initSpec.Height = kSize;
        initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
        toneMap->Init(initSpec);
        toneMap->SetPostProcessUBO(postProcessUbo);
        toneMap->SetUnderwaterFogUBO(underwaterUbo);
        auto producer = Ref<PatternProducerPass>::Create(midGray, blitShader);
        return RunSinglePassChain(kSize, producer, toneMap, "ToneMapPass", ResourceNames::ToneMapColor,
                                  [](FrameBlackboard& blackboard, RGFramebufferHandle handle)
                                  { blackboard.Post.ToneMapColor = handle; });
    };
    const auto expected = [&](f32 exposure, bool clipOnly)
    {
        const glm::vec3 scene(128.0f / 255.0f * exposure);
        return NitsToComposition(ToneMapForHdrDisplay(scene, mapping, clipOnly), mapping, 1.0f).r * 255.0f;
    };
    const auto redAt = [kSize](const TArray64<u8>& img, u32 x, u32 y)
    { return static_cast<f32>(img[(static_cast<sizet>(y) * kSize + x) * 4]); };

    const auto identity = runChain(1.0f, 1);
    ASSERT_EQ(identity.Num(), static_cast<sizet>(kSize) * kSize * 4);
    EXPECT_NEAR(expected(1.0f, false), 32.1f, 0.2f) << "the CPU twin moved: 100.4 nits / 800 below the knee";
    EXPECT_NEAR(redAt(identity, 32, 32), expected(1.0f, false), 1.5f) << "below the knee the HDR curve is the identity";

    const auto shoulder = runChain(4.0f, 1);
    ASSERT_EQ(shoulder.Num(), static_cast<sizet>(kSize) * kSize * 4);
    EXPECT_NEAR(redAt(shoulder, 32, 32), expected(4.0f, false), 1.5f) << "402 nits must land on the EETF shoulder";
    EXPECT_LT(expected(4.0f, false), 4.0f * 128.0f / 255.0f * 200.0f / 800.0f * 255.0f - 5.0f)
        << "the shoulder compresses: 402 nits does not come out at 402";

    const auto clipped = runChain(8.0f, 0);
    ASSERT_EQ(clipped.Num(), static_cast<sizet>(kSize) * kSize * 4);
    EXPECT_NEAR(redAt(clipped, 32, 32), 600.0f / 800.0f * 255.0f, 1.5f) << "None clips at the 600-nit peak";

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), 0u);
    m_ExtraSetup = nullptr;
}

// =============================================================================
// VolumetricFog: two compute dispatches (scatter 4x4x4 locals, integrate
// 8x8x1) over pass-owned RGBA16F Texture3D volumes, run TWICE so the
// cross-frame scatter ping-pong + temporal-history path execute too.
//
// Contract — analytic, on the raw readback of the integrated volume's centre
// column: for a UNIFORM medium with albedo-1 fog colour the Hillaire
// integration telescopes, so per slice  accumulated + transmittance == 1
// exactly, transmittance decays monotonically along z, and the near slices
// carry less accumulated fog than the far slices (total optical depth
// D=0.05 x ~60m => far transmittance ~ exp(-3) ~ 0.05). A dead scatter
// (density 0) pins a=1/r=0 and fails the far-slice bounds; a dead integrate
// leaves zeros and fails the identity.
//
// The volumes are 3D images with no engine readback (by design); the test
// reads the integrated volume back RAW: an engine barrier moves it
// StorageWrite -> TransferRead (tracker-true), then vkCmdCopyImageToBuffer
// into a host-visible buffer created here.
//
// Fixture-supplied inputs (bind-everything rule): FogData@17 (uniform
// medium), FogVolumes@20 / ShadowData@6 / ForwardPlus@25 / Atmosphere@54 all
// zeroed (=> local volumes off, CSM tap unshadowed, cluster loop off, cloud
// shadow off), zeroed cluster-list SSBOs @9/10/11/12/18 (never dereferenced
// with the cluster loop off, bound to keep every declared binding fed). The
// pass itself binds the CSM/atlas placeholder handles and the froxel UBO@46.
// Camera matrices come from Renderer3D's statics — set through the getters'
// storage since production writes them in RenderPipeline::PrepareFrame, which
// never runs headlessly.
//
// Layout note (#691, reported in the plan): the pass's
// volumes are import-only graph resources, so the planner emits no barriers
// for them — the fixture pre-transitions each volume to its FIRST use's
// descriptor-baked layout per frame (storage => GENERAL, sampled =>
// SHADER_READ_ONLY). The one boundary the fixture cannot reach is
// INSIDE Execute: integrate samples the volume scatter just image-stored,
// where the pass's GL-shaped MemoryBarrier orders memory but cannot
// transition GENERAL -> SHADER_READ_ONLY. Content is well-defined on
// desktop implementations and the validation layers cannot observe
// heap-descriptor accesses; the principled fix (a layout-aware mid-pass
// barrier seam) is engine work outside this tenant.
// =============================================================================
TEST_F(VulkanPassSuite, VolumetricFogIntegratesAUniformMediumMonotonically)
{
    VulkanFrameArena::Get().BeginFrame(0);

    constexpr u32 kVolW = VolumetricFogPass::kVolumeWidth;
    constexpr u32 kVolH = VolumetricFogPass::kVolumeHeight;
    constexpr u32 kVolD = VolumetricFogPass::kVolumeDepth;

    // The compile gate comes FIRST, before any process-global state is
    // touched. It is a REGRESSION GUARD, not a live blocker: the froxel chain
    // compiles today. It exists because writing this tenant is what found the
    // Vulkan compute includer resolving relative includes against the fixed
    // shader root ("assets/shaders" + "../include/..." = assets/include/,
    // which does not exist) instead of the including FILE's directory — so
    // FroxelFogScatter.comp's load-bearing includes (FogCommon.glsl,
    // FogVolumeCommon.glsl, AtmosphereShading.glsl) never expanded and the
    // shader failed glslang with hundreds of undeclared identifiers. That is
    // fixed in VulkanComputeShader; every .comp that compiled BEFORE the fix
    // (HZB/GTAO/Denoise/AutoExposure) only included BindlessHeap.glsl, whose
    // entire content is OLO_BINDLESS-guarded — a silently-tolerated failed
    // include, which is why the gap stayed invisible until this pass. If this
    // ever skips again, the includer regressed.
    {
        auto compileProbe = Ref<VolumetricFogPass>::Create();
        FramebufferSpecification probeSpec;
        probeSpec.Width = 128;
        probeSpec.Height = 128;
        compileProbe->Init(probeSpec);
        if (!compileProbe->IsReadyForExecution())
        {
            GTEST_SKIP() << "FroxelFogScatter/Integrate .comp failed to compile on Vulkan — check the compute "
                            "route's include resolution (VulkanComputeShader must pass the .comp file's own "
                            "directory to ProcessIncludes) and the device-feature set; this gate exists because "
                            "exactly that includer bug once silently blocked this tenant.";
        }
    }

    // --- Renderer3D statics the pass reads (restored at test end) ----------
    const glm::mat4 savedView = Renderer3D::GetViewMatrix();
    const glm::mat4 savedProjection = Renderer3D::GetProjectionMatrix();
    const FogSettings savedFog = Renderer3D::GetFogSettings();
    const glm::mat4 projection = glm::perspectiveRH_NO(glm::radians(90.0f), 1.0f, 0.1f, 100.0f);
    const_cast<glm::mat4&>(Renderer3D::GetViewMatrix()) = glm::mat4(1.0f);
    const_cast<glm::mat4&>(Renderer3D::GetProjectionMatrix()) = projection;
    Renderer3D::GetFogSettings().End = 60.0f; // fog volume spans [0.1, 60]

    // --- every UBO/SSBO the two .comp shaders declare -----------------------
    constexpr f32 kDensity = 0.05f;
    FogUBOData fogData{};
    fogData.ColorAndDensity = glm::vec4(1.0f, 1.0f, 1.0f, kDensity); // albedo-1 white fog
    fogData.DistanceParams = glm::vec4(0.0f, 60.0f, 0.0f, 0.0f);     // heightFalloff 0 => uniform
    fogData.ScatterParams = glm::vec4(0.0f);
    fogData.RayleighColorAndMaxOpacity = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    fogData.SunDirection = glm::vec4(0.0f, -1.0f, 0.0f, 0.0f);
    fogData.Flags = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f); // scatteringEnabled (z) OFF
    fogData.NoiseParams = glm::vec4(0.0f);             // noiseIntensity 0 => uniform
    fogData.VolumetricParams = glm::vec4(0.0f);        // absorption 0, light shafts OFF
    auto fogUbo = UniformBuffer::Create(sizeof(FogUBOData), ShaderBindingLayout::UBO_FOG);
    fogUbo->SetData(&fogData, sizeof(fogData));

    FogVolumesUBOData fogVolumes{}; // count 0 — no local volumes
    auto fogVolumesUbo = UniformBuffer::Create(sizeof(FogVolumesUBOData), ShaderBindingLayout::UBO_FOG_VOLUMES);
    fogVolumesUbo->SetData(&fogVolumes, sizeof(fogVolumes));

    auto shadowData = std::make_unique<UBOStructures::ShadowUBO>(); // zeroed => DirectionalShadowEnabled 0
    std::memset(shadowData.get(), 0, sizeof(UBOStructures::ShadowUBO));
    auto shadowUbo = UniformBuffer::Create(UBOStructures::ShadowUBO::GetSize(), ShaderBindingLayout::UBO_SHADOW);
    shadowUbo->SetData(shadowData.get(), UBOStructures::ShadowUBO::GetSize());

    UBOStructures::ForwardPlusUBO forwardPlusData{}; // Enabled 0 => cluster loop self-gates
    auto forwardPlusUbo =
        UniformBuffer::Create(UBOStructures::ForwardPlusUBO::GetSize(), ShaderBindingLayout::UBO_FORWARD_PLUS);
    forwardPlusUbo->SetData(&forwardPlusData, sizeof(forwardPlusData));

    UBOStructures::AtmosphereShadingUBO atmosphereData{}; // cloud shadow disabled
    auto atmosphereUbo = UniformBuffer::Create(UBOStructures::AtmosphereShadingUBO::GetSize(),
                                               ShaderBindingLayout::UBO_ATMOSPHERE_SHADING);
    atmosphereUbo->SetData(&atmosphereData, sizeof(atmosphereData));

    // Cluster light lists (SSBOs 9/10/11/12/18): never dereferenced with the
    // cluster loop off; small zeroed buffers keep the declared bindings fed.
    const std::array<f32, 16> zeros{};
    std::array<Ref<StorageBuffer>, 5> clusterBuffers;
    const std::array<u32, 5> clusterBindings = { 9u, 10u, 11u, 12u, 18u };
    for (sizet i = 0; i < clusterBindings.size(); ++i)
    {
        clusterBuffers[i] = StorageBuffer::Create(static_cast<u32>(zeros.size() * sizeof(f32)), clusterBindings[i]);
        clusterBuffers[i]->SetData(zeros.data(), static_cast<u32>(zeros.size() * sizeof(f32)));
        clusterBuffers[i]->Bind();
    }

    // --- the pass, through the real graph -----------------------------------
    auto fogPass = Ref<VolumetricFogPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = 128;
    initSpec.Height = 128;
    fogPass->Init(initSpec);
    ASSERT_TRUE(fogPass->IsReadyForExecution())
        << "FroxelFogScatter.comp / FroxelFogIntegrate.comp must compile through shaderc(vulkan_1_4)";
    fogPass->SetEnabled(true);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const auto transitionVolume = [&api](RHI::ResourceHandle volume, RHI::Access before, RHI::Access after)
    {
        RHI::Barrier barrier{};
        barrier.Resource = volume;
        barrier.Before = before;
        barrier.After = after;
        api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &barrier, 1 });
    };

    RHI::ResourceHandle scatter0{};
    RHI::ResourceHandle scatter1{};
    const RHI::ResourceHandle integrated = fogPass->GetIntegratedVolumeID();
    ASSERT_TRUE(integrated.IsValid());

    // The pass binds the CSM/atlas placeholder array (no real shadow maps
    // headlessly). Materialise it EAGERLY — a VulkanTexture2DArray since the
    // factory grew its Vulkan arm — so frame 1 can pre-transition it out of
    // UNDEFINED to the sampled layout its descriptor bakes (the shadow taps
    // are gated off, so its garbage content is never read).
    const RHI::ResourceHandle shadowPlaceholder = ShadowMap::GetCSMPlaceholderHandle();
    ASSERT_TRUE(shadowPlaceholder.IsValid())
        << "the CSM placeholder must construct on the Vulkan backend (VulkanTexture2DArray)";

    // Frame 1: fresh history (weight 0). The imports registered by Setup give
    // the fixture the scatter handles for the pre-transitions.
    {
        RenderGraph graph;
        graph.SetTransientMaterializationEnabled(true);
        graph.AddNode(fogPass);
        graph.SetFinalPass("VolumetricFogPass");
        graph.BuildFrameGraph();

        scatter0 = graph.ResolveTextureHandle(graph.GetTextureHandle("FroxelFogScatter0"));
        scatter1 = graph.ResolveTextureHandle(graph.GetTextureHandle("FroxelFogScatter1"));
        ASSERT_TRUE(scatter0.IsValid()) << "Setup must import the scatter ping volume";
        ASSERT_TRUE(scatter1.IsValid()) << "Setup must import the scatter pong volume";

        SubmitFrame(
            [&]()
            {
                // DELIBERATELY no first-use transitions here. This tenant used
                // to hand-transition all four volumes out of UNDEFINED, which
                // silently supplied what production omitted: BindImageTexture
                // baked GENERAL into its descriptor without ever transitioning
                // the image, so every pass-owned storage volume reached its
                // first imageStore still in UNDEFINED. Because the test did
                // the backend's job, it could not fail. The backend now does
                // its own bind-time transitions, so leaving these out is what
                // makes the tenant exercise the production path — a regression
                // there resurfaces as the validation errors TearDown asserts on.
                graph.Execute();
            });

        EXPECT_TRUE(fogPass->RanThisFrame()) << "frame 1: the compute chain must have dispatched";
        for (const auto& failure : graph.GetResolveFailures())
        {
            ADD_FAILURE() << "frame 1 resolve failure: pass='" << failure.PassName.ToView() << "' reason='" << failure.Reason.ToView()
                          << "' x" << failure.Count;
        }
    }

    // Frame 2: the ping-pong swaps (scatter[1] becomes the write target,
    // scatter[0] the history) and the temporal path blends at weight 0.9.
    // The readback rides this frame's tail.
    constexpr sizet kTexelCount = static_cast<sizet>(kVolW) * kVolH * kVolD;
    constexpr VkDeviceSize kReadbackBytes = kTexelCount * 8u; // RGBA16F
    VkBuffer readbackBuffer = VK_NULL_HANDLE;
    VkDeviceMemory readbackMemory = VK_NULL_HANDLE;
    {
        VkBufferCreateInfo bufferInfo{};
        bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = kReadbackBytes;
        bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ASSERT_EQ(vkCreateBuffer(m_Device->GetDevice(), &bufferInfo, nullptr, &readbackBuffer), VK_SUCCESS);

        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(m_Device->GetDevice(), readbackBuffer, &requirements);
        VkPhysicalDeviceMemoryProperties memoryProperties{};
        vkGetPhysicalDeviceMemoryProperties(m_Device->GetPhysicalDevice(), &memoryProperties);
        u32 memoryType = UINT32_MAX;
        constexpr VkMemoryPropertyFlags kHostFlags =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (u32 i = 0; i < memoryProperties.memoryTypeCount; ++i)
        {
            if ((requirements.memoryTypeBits & (1u << i)) != 0u &&
                (memoryProperties.memoryTypes[i].propertyFlags & kHostFlags) == kHostFlags)
            {
                memoryType = i;
                break;
            }
        }
        ASSERT_NE(memoryType, UINT32_MAX) << "no host-visible coherent memory type for the volume readback";

        VkMemoryAllocateInfo allocInfo{};
        allocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocInfo.allocationSize = requirements.size;
        allocInfo.memoryTypeIndex = memoryType;
        ASSERT_EQ(vkAllocateMemory(m_Device->GetDevice(), &allocInfo, nullptr, &readbackMemory), VK_SUCCESS);
        ASSERT_EQ(vkBindBufferMemory(m_Device->GetDevice(), readbackBuffer, readbackMemory, 0), VK_SUCCESS);
    }

    {
        RenderGraph graph;
        graph.SetTransientMaterializationEnabled(true);
        graph.AddNode(fogPass);
        graph.SetFinalPass("VolumetricFogPass");
        graph.BuildFrameGraph();

        // Resolved OUTSIDE the lambda: no gtest fatals inside the recording
        // bracket (a fatal there skips EndRecording and cascades).
        const u64 native = RHI::ResourceRegistry::Get().ResolveNativeForBackend(integrated);
        ASSERT_NE(native, 0u);

        SubmitFrame(
            [&]()
            {
                transitionVolume(scatter1, RHI::Access::ShaderSampleRead, RHI::Access::StorageWrite);
                transitionVolume(scatter0, RHI::Access::StorageWrite, RHI::Access::ShaderSampleRead);
                graph.Execute();

                // Readback tail: integrated volume -> host buffer, through the
                // engine barrier so the layout tracker stays true.
                transitionVolume(integrated, RHI::Access::StorageWrite, RHI::Access::TransferRead);
                VkBufferImageCopy region{};
                region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u };
                region.imageExtent = { kVolW, kVolH, kVolD };
                vkCmdCopyImageToBuffer(m_Cmd, reinterpret_cast<VkImage>(native),
                                       VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readbackBuffer, 1, &region);

                VkMemoryBarrier2 toHost{};
                toHost.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
                toHost.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
                toHost.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
                toHost.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
                toHost.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
                VkDependencyInfo dep{};
                dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
                dep.memoryBarrierCount = 1;
                dep.pMemoryBarriers = &toHost;
                vkCmdPipelineBarrier2(m_Cmd, &dep);
            });

        EXPECT_TRUE(fogPass->RanThisFrame()) << "frame 2: the compute chain must have dispatched";
        for (const auto& failure : graph.GetResolveFailures())
        {
            ADD_FAILURE() << "frame 2 resolve failure: pass='" << failure.PassName.ToView() << "' reason='" << failure.Reason.ToView()
                          << "' x" << failure.Count;
        }
        const auto& state = fogPass->GetFroxelVolumeState();
        EXPECT_TRUE(state.Valid);
        EXPECT_EQ(state.ScatterTextureID, scatter1) << "frame 2 must have written the OTHER scatter ping";
    }

    // --- decode + contract --------------------------------------------------
    {
        void* mapped = nullptr;
        ASSERT_EQ(vkMapMemory(m_Device->GetDevice(), readbackMemory, 0, VK_WHOLE_SIZE, 0, &mapped), VK_SUCCESS);
        const auto* halves = static_cast<const u16*>(mapped);

        const auto texel = [&](u32 x, u32 y, u32 z) -> glm::vec4
        {
            const sizet idx = ((static_cast<sizet>(z) * kVolH + y) * kVolW + x) * 4u;
            return { HalfToFloat(halves[idx + 0]), HalfToFloat(halves[idx + 1]), HalfToFloat(halves[idx + 2]),
                     HalfToFloat(halves[idx + 3]) };
        };

        const u32 cx = kVolW / 2u;
        const u32 cy = kVolH / 2u;
        f32 prevTransmittance = 1.0f + 1e-3f;
        f32 prevAccumulated = -1e-3f;
        for (u32 z = 0; z < kVolD; ++z)
        {
            const glm::vec4 v = texel(cx, cy, z);
            // Monotone: transmittance decays, in-scatter accumulates.
            EXPECT_LE(v.a, prevTransmittance + 2e-3f) << "transmittance must be non-increasing at slice " << z;
            EXPECT_GE(v.r, prevAccumulated - 2e-3f) << "accumulated fog must be non-decreasing at slice " << z;
            // Albedo-1 identity: accumulated + transmittance == 1 per slice.
            EXPECT_NEAR(v.r + v.a, 1.0f, 0.02f) << "energy identity broke at slice " << z;
            // Uniform white medium: channels agree.
            EXPECT_NEAR(v.r, v.g, 0.01f) << "channel divergence at slice " << z;
            EXPECT_NEAR(v.r, v.b, 0.01f) << "channel divergence at slice " << z;
            prevTransmittance = v.a;
            prevAccumulated = v.r;
        }

        const glm::vec4 nearSlice = texel(cx, cy, 0);
        const glm::vec4 farSlice = texel(cx, cy, kVolD - 1u);
        EXPECT_GT(nearSlice.a, 0.99f) << "the first exponential slice is ~1cm of fog";
        EXPECT_LT(nearSlice.r, 0.01f) << "near slices must carry almost no accumulated fog";
        EXPECT_GT(farSlice.r, 0.85f) << "far slices must have accumulated most of the in-scatter (1 - exp(-3))";
        EXPECT_LT(farSlice.a, 0.10f) << "optical depth 3 leaves ~5% transmittance at the far slice";
        EXPECT_GT(farSlice.a, 0.02f) << "transmittance must not collapse to zero (density over-count)";

        vkUnmapMemory(m_Device->GetDevice(), readbackMemory);
    }

    EXPECT_EQ(api.GetUnimplementedStubHitCount(), 0u) << "the froxel chain must not fall through to a stub";

    // --- restore what the tenant displaced ----------------------------------
    vkDeviceWaitIdle(m_Device->GetDevice());
    vkDestroyBuffer(m_Device->GetDevice(), readbackBuffer, nullptr);
    vkFreeMemory(m_Device->GetDevice(), readbackMemory, nullptr);
    // The pass's Execute lazily created the CSM/atlas placeholder array — a
    // process-static Ref that must die before this device tears down.
    ShadowMap::ShutdownPlaceholders();
    const_cast<glm::mat4&>(Renderer3D::GetViewMatrix()) = savedView;
    const_cast<glm::mat4&>(Renderer3D::GetProjectionMatrix()) = savedProjection;
    Renderer3D::GetFogSettings() = savedFog;
}

// =============================================================================
// GTAO: the hardest Wave B tenant — HZB mip-chain reduction (4 storage-image
// mips per dispatch batch, per-dispatch HZBParams UBO@59), the XeGTAO main
// dispatch (UBO@28, R8 storage outputs, HZB/normals/Hilbert samplers), one
// edge-aware denoise ping-pong pass (UBO@60), and the final CopyImageSubData
// into the graph-imported AO buffer — the call this suite's sibling
// VulkanRendererAPI::CopyImageSubData implementation exists for.
//
// Contracts, two-sided by construction:
//   A) UNIFORM depth => a flat wall head-on. Every horizon sample lies in the
//      receiver's tangent plane (horizonCos <= 0), the arc integral is exactly
//      the open hemisphere, and AO == 1 everywhere (GTAOPower 1 keeps the
//      curve linear). Bytes >= 250 across the whole buffer — this also proves
//      the copy landed, since the AO import is pre-seeded with zeros.
//   B) TWO-PLANE depth (far band above, near band below, the ContactShadow
//      stand-in): far-side receivers near the crease see the near wall raise
//      their horizon => visibly darker than receivers far from it, which stay
//      unoccluded. Denoise is edge-aware (the 33% depth step is far over its
//      2% threshold), so one blur pass cannot wash the crease out.
//
// Normals: the forward path's view-space shape (SceneNormalsAreViewSpace =
// true, identity view in the UBO), oct(0,0) = +Z encoded as byte (0,0).
// =============================================================================
TEST_F(VulkanPassSuite, GtaoIsOpenOnUniformDepthAndDarkensACrease)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    auto normalTexture = MakeSolidTexture(kSize, 0, 0, 0, 255); // oct(0,0) -> +Z view normal
    ASSERT_NE(normalTexture, nullptr);
    auto depthUniform = MakeSolidTexture(kSize, 128, 128, 128, 255);
    ASSERT_NE(depthUniform, nullptr);
    // Rows < 64 far wall (byte 128 -> view 0.2006 under the 90-degree
    // projection), rows >= 64 near wall (byte 64 -> view 0.1335) — the same
    // stand-in geometry the ContactShadow tenant marches against.
    auto depthCrease = MakeHorizontalSplitTexture(kSize, 64, { 128, 128, 128, 255 }, { 64, 64, 64, 255 });
    ASSERT_NE(depthCrease, nullptr);

    const glm::mat4 projection = glm::perspectiveRH_NO(glm::radians(90.0f), 1.0f, 0.1f, 100.0f);

    const auto runChain = [&](const Ref<Texture2D>& depthTexture) -> TArray64<u8>
    {
        TArray64<u8> aoBytes;

        // Caller-owned AO output, imported under the blackboard slot GTAO's
        // Setup declares TransferDest on. Pre-seeded ZEROS: the readback can
        // only pass if the pass's final image copy actually wrote it.
        TextureSpecification aoSpec;
        aoSpec.Width = kSize;
        aoSpec.Height = kSize;
        aoSpec.Format = ImageFormat::R8;
        aoSpec.GenerateMips = false;
        auto aoOutput = Texture2D::Create(aoSpec);
        if (!aoOutput)
        {
            ADD_FAILURE() << "R8 AO output texture creation failed";
            return aoBytes;
        }
        TArray64<u8> aoZeros(static_cast<sizet>(kSize) * kSize, 0u);
        aoOutput->SetData(aoZeros.GetData(), static_cast<u32>(aoZeros.Num()));

        auto gtao = Ref<GTAORenderPass>::Create();
        FramebufferSpecification initSpec;
        initSpec.Width = kSize;
        initSpec.Height = kSize;
        gtao->Init(initSpec); // HZB.comp + GTAO.comp + GTAO_Denoise.comp + Hilbert LUT (R16UI upload)
        if (!gtao->IsReadyForExecution())
        {
            ADD_FAILURE() << "GTAO compute shaders must compile through shaderc(vulkan_1_4)";
            return aoBytes;
        }

        PostProcessSettings settings{};
        settings.GTAOEnabled = true;
        settings.ActiveAOTechnique = AOTechnique::GTAO;
        settings.GTAORadius = 0.3f;
        settings.GTAOPower = 1.0f; // linear visibility — the analytic bounds below assume no contrast curve
        settings.GTAOFalloffRange = 0.2f;
        settings.GTAOSampleDistribution = 1.0f;
        settings.GTAOThinCompensation = 0.0f;
        settings.GTAODenoiseEnabled = true;
        settings.GTAODenoisePasses = 1; // odd => the final copy sources the PONG target
        settings.TAAEnabled = false;    // fixed noise phase — deterministic across the two chains
        gtao->SetSettings(settings);

        auto gtaoData = std::make_unique<UBOStructures::GTAOUBO>();
        auto gtaoUbo = UniformBuffer::Create(UBOStructures::GTAOUBO::GetSize(), ShaderBindingLayout::UBO_GTAO);
        gtao->SetGTAOUBO(gtaoUbo, gtaoData.get());
        gtao->SetProjectionMatrix(projection);
        gtao->SetViewMatrix(glm::mat4(1.0f)); // unused: the normals are already view-space

        RenderGraph graph;
        graph.SetTransientMaterializationEnabled(true);
        auto& blackboard = graph.GetBlackboard();

        RGResourceDesc importDesc;
        importDesc.Kind = RGResourceHandle::Kind::Texture2D;
        importDesc.Format = RGResourceFormat::RGBA8UNorm;
        importDesc.Width = kSize;
        importDesc.Height = kSize;
        blackboard.Scene.SceneDepth =
            graph.ImportTextureHandle(ResourceNames::SceneDepth, depthTexture->GetRHIHandle(), importDesc);
        blackboard.Scene.SceneNormals =
            graph.ImportTextureHandle(ResourceNames::SceneNormals, normalTexture->GetRHIHandle(), importDesc);
        blackboard.Scene.SceneNormalsAreViewSpace = true;

        RGResourceDesc aoDesc;
        aoDesc.Kind = RGResourceHandle::Kind::Texture2D;
        aoDesc.Format = RGResourceFormat::R8UNorm;
        aoDesc.Width = kSize;
        aoDesc.Height = kSize;
        blackboard.AO.AOBuffer = graph.ImportTextureHandle(ResourceNames::AOBuffer, aoOutput->GetRHIHandle(), aoDesc);

        // The GTAO scratch set, declared with the production recipe
        // (RenderPipeline's scene-band block): a pow2 R32F HZB with a full mip
        // chain + per-mip views, and three R8 storage scratch planes.
        u32 mipCount = 1u;
        for (u32 mipW = kSize, mipH = kSize; mipW > 1u || mipH > 1u; ++mipCount)
        {
            mipW = mipW > 1u ? (mipW / 2u) : 1u;
            mipH = mipH > 1u ? (mipH / 2u) : 1u;
        }
        RGResourceDesc hzbDesc;
        hzbDesc.Kind = RGResourceHandle::Kind::Texture2D;
        hzbDesc.Format = RGResourceFormat::R32Float;
        hzbDesc.Width = kSize; // 128 is already pow2
        hzbDesc.Height = kSize;
        hzbDesc.MipLevels = mipCount;
        hzbDesc.DebugName = std::string(ResourceNames::HZBDepth);
        blackboard.Scratch.HZBDepth = graph.AllocateTransientTextureHandle(ResourceNames::HZBDepth, hzbDesc);
        for (u32 mip = 0u; mip < std::min<u32>(mipCount, FrameBlackboard::MaxHZBMipViews); ++mip)
        {
            const auto mipViewName = std::string(ResourceNames::HZBDepth) + "Mip" + std::to_string(mip);
            blackboard.Scratch.HZBDepthMipViews[mip] =
                graph.CreateTextureMipView(mipViewName, blackboard.Scratch.HZBDepth, mip);
        }

        RGResourceDesc scratchDesc;
        scratchDesc.Kind = RGResourceHandle::Kind::Texture2D;
        scratchDesc.Format = RGResourceFormat::R8UNorm;
        scratchDesc.Width = kSize;
        scratchDesc.Height = kSize;
        scratchDesc.DebugName = "GTAOEdge";
        blackboard.Scratch.GTAOEdge = graph.AllocateTransientTextureHandle("GTAOEdge", scratchDesc);
        scratchDesc.DebugName = std::string(ResourceNames::GTAODenoisePing);
        blackboard.Scratch.GTAODenoisePing =
            graph.AllocateTransientTextureHandle(ResourceNames::GTAODenoisePing, scratchDesc);
        scratchDesc.DebugName = std::string(ResourceNames::GTAODenoisePong);
        blackboard.Scratch.GTAODenoisePong =
            graph.AllocateTransientTextureHandle(ResourceNames::GTAODenoisePong, scratchDesc);

        graph.AddNode(gtao);
        graph.SetFinalPass("GTAOPass");
        graph.BuildFrameGraph();

        auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
        SubmitFrame(
            [&]()
            {
                graph.Execute();

                // TRANSFER_DST after the pass's final copy; GetData's one-shot
                // readback assumes the SHADER_READ_ONLY steady state.
                RHI::Barrier toSampled{};
                toSampled.Resource = aoOutput->GetRHIHandle();
                toSampled.Before = RHI::Access::TransferWrite;
                toSampled.After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
            });

        for (const auto& failure : graph.GetResolveFailures())
        {
            ADD_FAILURE() << "GTAO resolve failure: pass='" << failure.PassName.ToView() << "' reason='" << failure.Reason.ToView()
                          << "' x" << failure.Count;
        }
        EXPECT_EQ(api.GetUnimplementedStubHitCount(), 0u)
            << "the GTAO chain (incl. CopyImageSubData) must not fall through to a stub";

        if (!aoOutput->GetData(aoBytes, 0))
        {
            ADD_FAILURE() << "AO readback failed";
        }
        return aoBytes;
    };

    const auto aoAt = [kSize](const TArray64<u8>& img, u32 x, u32 y)
    { return static_cast<int>(img[static_cast<sizet>(y) * kSize + x]); };
    const auto rowMean = [&](const TArray64<u8>& img, u32 y)
    {
        int sum = 0;
        int count = 0;
        for (u32 x = 24; x <= 104; x += 8)
        {
            sum += aoAt(img, x, y);
            ++count;
        }
        return sum / count;
    };

    // A) uniform depth — the CONTROL image. Centre pixels view the wall
    // nearly along their normals and integrate the open hemisphere (~1);
    // toward the corners the per-pixel view vector tilts up to ~54 degrees
    // at this 90-degree FOV and the slice integral legitimately dips (the
    // XeGTAO projected-normal weighting; observed floor ~188 at the extreme
    // corners). The floor catches the classic collapses — the 0.03
    // visibility clamp (byte 8), garbage normals (~0), or a dead final copy
    // (the AO import is pre-seeded ZEROS).
    const auto open = runChain(depthUniform);
    ASSERT_EQ(open.Num(), static_cast<sizet>(kSize) * kSize);
    int minAO = 255;
    for (const u8 v : open)
        minAO = std::min(minAO, static_cast<int>(v));
    EXPECT_GE(minAO, 180) << "uniform depth must stay near-open everywhere (collapse floor)";
    {
        int centerSum = 0;
        int centerCount = 0;
        for (u32 y = 44; y <= 84; y += 4)
        {
            for (u32 x = 44; x <= 84; x += 4)
            {
                centerSum += aoAt(open, x, y);
                ++centerCount;
            }
        }
        EXPECT_GE(centerSum / centerCount, 240)
            << "near-axial pixels of a flat wall must integrate the open hemisphere (AO ~ 1)";
    }

    // B) crease vs the paired control. Observed field (deterministic: fixed
    // noise phase): far-side rows darken progressively toward the crease
    // (row0 238, row8 240, row56 194, row62 160 vs control 240-254), the
    // near-side rows stay OPEN (row66 254 — their depth step goes AWAY from the
    // camera, an occluder must be in FRONT), and the deep near side matches the
    // control. A per-pixel CPU port of GTAO.comp for this input predicts
    // 241 / 243 / 197 / 165 on both row orders; the same port with the
    // pre-#1463 horizons reproduces the old field (row8 192, row56 180,
    // row62 163).
    const auto crease = runChain(depthCrease);
    ASSERT_EQ(crease.Num(), static_cast<sizet>(kSize) * kSize);
    const int open62 = rowMean(open, 62);
    const int crease62 = rowMean(crease, 62);
    EXPECT_GE(open62 - crease62, 40) << "the near wall must darken the far-side crease row vs the control";
    EXPECT_LE(rowMean(crease, 62) + 5, rowMean(crease, 56))
        << "occlusion must weaken with distance from the crease (62 -> 56)";
    EXPECT_LE(rowMean(crease, 56) + 5, rowMean(crease, 8))
        << "occlusion must keep weakening with distance from the crease (56 -> 8)";
    // The IMAGE BORDER, far from the crease, matches the control. GTAO's
    // off-screen samples clamp to the edge texel; a linear fetch at uv 0
    // through a Repeat sampler blended in the OPPOSITE edge's depth (here the
    // near band), and row 0 read 103 against the control's 240.
    EXPECT_LE(std::abs(rowMean(crease, 0) - rowMean(open, 0)), 10)
        << "the far band's top row must match the uniform control: an off-screen GTAO sample read depth from the "
           "opposite screen edge (GTAO.comp SampleHZBDepth)";
    EXPECT_GE(rowMean(crease, 66), 240)
        << "near-side receivers see the depth step BEHIND them — no occlusion (sign correctness)";
    EXPECT_LE(std::abs(rowMean(crease, 120) - rowMean(open, 120)), 10)
        << "the deep near side must match the uniform control (the crease is local)";
}

// =============================================================================
// FluidIntermediates: raw-target bring-up + the graph-level gating contracts.
// The three engine gaps the floor predecessor of this tenant documented are
// all CLOSED now:
//
//   1. (CLOSED in this batch — #691) The raw-handle resource family
//      (CreateTexture2DHandle, CreateFramebufferHandle,
//      AttachFramebufferColor/DepthTexture, SetFramebufferDrawAttachments,
//      IsFramebufferComplete, SetTextureFilter/Wrap,
//      DeleteTexture/DeleteFramebuffer) has a real Vulkan arm: raw handles
//      are backed by real VulkanTexture2D/VulkanFramebuffer objects owned by
//      the VulkanRaw{Texture,Framebuffer}Registry side tables, so
//      CreateTargets() builds the splat FBOs for real below.
//   2. (CLOSED earlier) FluidSmooth.comp could not compile: the Vulkan
//      compute includer resolved "../include/FluidRenderCommon.glsl" against
//      the shader root instead of the including file's directory. Fixed in
//      VulkanComputeShader; see the VolumetricFog tenant's compile gate.
//   3. (CLOSED earlier) vkCreateShaderModule rejected the
//      FluidDepthSplat/FluidThickness fragment SPIR-V, because glslang lowers
//      `discard` to OpDemoteToHelperInvocation under vulkan1.4 and the device
//      did not enable shaderDemoteToHelperInvocation (VUID-
//      VkShaderModuleCreateInfo-pCode-08740). VulkanDevice now enables it.
//
// What this tenant pins:
//   a. Init() + SetupFramebuffer() walk the raw family for REAL with zero
//      stub hits: 4 raw textures (R32F pair, RG16F thickness, the D32Float
//      splat-z that must come out with a depth aspect), 2 raw FBOs, attach +
//      draw-attachment selection + the IsFramebufferComplete gate. Live
//      target ids afterwards ARE the completeness signal — CreateTargets
//      releases everything when the gate says no — and IsReadyForExecution()
//      confirms the shader/UBO/VAO half.
//   b. The no-draw early-out through the REAL graph: with an empty draw list
//      Setup declares NOTHING (the issue #530 fingerprint gate) and Execute
//      returns without running — graph green, zero stubs.
//   c. The one-shot draw-list contract: a submitted draw (real particle
//      SSBOs) is CONSUMED by the very next Execute even when the guard chain
//      then rejects the frame — here the missing scene-depth attachment (the
//      blackboard carries none), which gates AFTER the target guards but
//      BEFORE the splat body records anything — a skipped frame can never
//      replay stale draws.
// The full splat + smooth EXECUTE body (two instanced draw loops + the
// compute ping-pong into the raw targets, driven by a scene-depth import) is
// the remaining promotion for this tenant.
// =============================================================================
TEST_F(VulkanPassSuite, MountainSelectSplitsTheNearCornerButKeepsTheDistantParent)
{
    // One 10 km interior node. At this projection and target it splits within
    // 2.5 km. The eye is 100 m from one corner but 7 km from the centre.
    VulkanFrameArena::Get().BeginFrame(0);
    auto shader = ComputeShader::Create("assets/shaders/compute/TerrainNodeSelect.comp");
    ASSERT_TRUE(shader && shader->IsValid());
    using Layout = ShaderBindingLayout;
    UBOStructures::TerrainCullUBO params{};
    for (auto& plane : params.FrustumPlanes)
        plane = { 0, 0, 0, 1 }; // keep the entire footprint
    params.SizeAndTarget = { 40000, 40000, 8, 1 };
    params.LevelParams = { 3, 1, 64, 6 };
    params.BufferParams = { 4, 8, 85, 0 };
    auto ubo = UniformBuffer::Create(sizeof(params), Layout::UBO_TERRAIN_CULL);
    auto state = StorageBuffer::Create(48, Layout::SSBO_TERRAIN_CULL_STATE, StorageBufferUsage::DynamicCopy);
    auto bounds = StorageBuffer::Create(85 * sizeof(glm::vec2), Layout::SSBO_TERRAIN_NODE_BOUNDS);
    auto root = StorageBuffer::Create(4, Layout::SSBO_TERRAIN_NODE_LIST_IN);
    auto children = StorageBuffer::Create(16, Layout::SSBO_TERRAIN_NODE_LIST_OUT, StorageBufferUsage::DynamicCopy);
    auto visible = StorageBuffer::Create(8, Layout::SSBO_TERRAIN_VISIBLE_NODES, StorageBufferUsage::DynamicCopy);
    auto splits = StorageBuffer::Create(85 * sizeof(u32), Layout::SSBO_TERRAIN_SPLIT_MAP, StorageBufferUsage::DynamicCopy);
    ASSERT_TRUE(ubo && state && bounds && root && children && visible && splits);
    std::array<glm::vec2, 85> range;
    range.fill(glm::vec2(0, 1500));
    const u32 rootIndex = (2u << 28) | (1u << 14) | 1u;
    const std::array<u32, 12> initial{ 1 };
    for (const bool nearCorner : { true, false })
    {
        params.CameraAndProjScale = { 10000, nearCorner ? 1600.0f : 9500.0f, 10000, 2 };
        SubmitFrame([&]()
                    {
            ubo->SetData(&params, sizeof(params));
            ubo->Bind();
            state->SetData(initial.data(), sizeof(initial));
            state->Bind();
            bounds->SetData(&range, sizeof(range));
            bounds->Bind();
            root->SetData(&rootIndex, sizeof(rootIndex));
            root->Bind();
            children->Bind();
            visible->Bind();
            splits->Bind();
            shader->Bind();
            RenderCommand::DispatchCompute(1, 1, 1); });
        std::array<u32, 4> counts{};
        state->GetData(counts.data(), sizeof(counts));
        EXPECT_EQ(counts[1], nearCorner ? 4u : 0u);
        EXPECT_EQ(counts[2], nearCorner ? 0u : 1u);
        EXPECT_EQ(counts[3], 0u);
    }
}

TEST_F(VulkanPassSuite, GpuProducedStorageSeedsStayOrderedAcrossTwoDispatches)
{
    auto shader = ComputeShader::Create("assets/shaders/compute/UploadOrderRead.comp");
    ASSERT_TRUE(shader && shader->IsValid());
    auto source = StorageBuffer::Create(sizeof(u32), 31, StorageBufferUsage::DynamicCopy);
    auto firstOutput = StorageBuffer::Create(sizeof(u32), 32, StorageBufferUsage::DynamicCopy);
    auto secondOutput = StorageBuffer::Create(sizeof(u32), 32, StorageBufferUsage::DynamicCopy);
    ASSERT_TRUE(source && firstOutput && secondOutput);

    SubmitFrame([&]()
                {
                    const u32 first = 17;
                    source->SetData(&first, sizeof(first));
                    source->Bind();
                    firstOutput->Bind();
                    shader->Bind();
                    RenderCommand::DispatchCompute(1, 1, 1);

                    const u32 second = 29;
                    source->SetData(&second, sizeof(second));
                    secondOutput->Bind();
                    RenderCommand::DispatchCompute(1, 1, 1); });
    u32 firstRead = 0;
    u32 secondRead = 0;
    firstOutput->GetData(&firstRead, sizeof(firstRead));
    secondOutput->GetData(&secondRead, sizeof(secondRead));
    EXPECT_EQ(firstRead, 17u);
    EXPECT_EQ(secondRead, 29u);
}

TEST_F(VulkanPassSuite, FluidSolverConsumesTwoDistinctEmitBatches)
{
    GPUFluidSolver solver(16);
    ASSERT_TRUE(solver.IsValid());

    FluidSolverParams params;
    params.BoundsMin = { -1.0f, -1.0f, -1.0f };
    params.BoundsMax = { 1.0f, 1.0f, 1.0f };
    params.SolverIterations = 1;

    const GPUFluidEmitEntry first{ .Position = { -0.5f, 0.0f, 0.0f, 0.0f },
                                   .Velocity = { 0.0f, 0.0f, 0.0f, 0.0f } };
    const GPUFluidEmitEntry second{ .Position = { 0.5f, 0.0f, 0.0f, 0.0f },
                                    .Velocity = { 0.0f, 0.0f, 0.0f, 0.0f } };
    FluidBodyProxy proxy{};
    proxy.Position = { 0.8f, 0.8f, 0.8f, static_cast<f32>(FluidBodyProxyShape::Sphere) };
    proxy.Rotation = { 0.0f, 0.0f, 0.0f, 1.0f };
    proxy.HalfExtents = { 0.1f, 0.0f, 0.0f, 0.0f };
    SubmitFrame([&]()
                {
                    solver.Emit(std::span(&first, 1));
                    solver.Step(params, 1.0f / 60.0f, std::span(&proxy, 1), {});
                    proxy.Position.x = -0.8f;
                    solver.Emit(std::span(&second, 1));
                    solver.Step(params, 1.0f / 60.0f, std::span(&proxy, 1), {}); });
    EXPECT_EQ(solver.RefreshExactCount(), 2u);
    std::array<glm::vec4, 2> positions{};
    solver.GetPositionsSSBO()->GetData(positions.data(), static_cast<u32>(sizeof(positions)));
    EXPECT_LT(positions[0].x, -0.25f);
    EXPECT_GT(positions[1].x, 0.25f);

    solver.SeedParticles({}); // a post-dispatch Vulkan reset must fail closed
    EXPECT_EQ(solver.RefreshExactCount(), 2u);

    solver.Reload();
    const GPUFluidEmitEntry afterReload{ .Position = { 0.0f, 0.0f, 0.5f, 0.0f },
                                         .Velocity = { 0.0f, 0.0f, 0.0f, 0.0f } };
    solver.Emit(std::span(&afterReload, 1));
    SubmitFrame([&]()
                { solver.Step(params, 1.0f / 60.0f, {}, {}); });
    EXPECT_EQ(solver.RefreshExactCount(), 3u);
}

TEST_F(VulkanPassSuite, FluidIntermediatesBuildsRawTargetsAndPinsTheNoDrawEarlyOutThroughTheGraph)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    auto fluid = Ref<FluidIntermediatesPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    fluid->Init(initSpec);                 // splat/thickness shaders + FluidSmooth.comp + UBO + splat VAO
    fluid->SetupFramebuffer(kSize, kSize); // CreateTargets: the raw texture/FBO family, for real (gap 1 closed)
    fluid->SetEnabled(true);

    ASSERT_TRUE(fluid->IsReadyForExecution())
        << "fluid shaders/UBO/VAO must come up on Vulkan (gaps 2+3 stay closed)";
    EXPECT_TRUE(fluid->GetSmoothedDepthTextureID().IsValid())
        << "raw R32F depth target must survive the IsFramebufferComplete gate (raw family bring-up)";
    EXPECT_TRUE(fluid->GetThicknessTextureID().IsValid())
        << "raw RG16F thickness target must survive the IsFramebufferComplete gate (raw family bring-up)";
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore)
        << "raw target creation (textures, FBOs, attach, filter/wrap, completeness) must not fall through "
           "to an unimplemented stub";

    // (b) empty draw list: Setup declares nothing, Execute early-returns.
    {
        RenderGraph graph;
        graph.SetTransientMaterializationEnabled(true);
        graph.AddNode(fluid);
        graph.SetFinalPass("FluidIntermediatesPass");
        graph.BuildFrameGraph();

        SubmitFrame([&]()
                    { graph.Execute(); });

        EXPECT_FALSE(fluid->RanThisFrame()) << "no draws => the pass must not run";
        for (const auto& failure : graph.GetResolveFailures())
        {
            ADD_FAILURE() << "fluid resolve failure: pass='" << failure.PassName.ToView() << "' reason='" << failure.Reason.ToView()
                          << "' x" << failure.Count;
        }
    }

    // (c) a real submitted draw is consumed even though the guard chain then
    // rejects the frame: targets and readiness pass now, so the gate that
    // fires is the unresolved scene-depth attachment — still before any
    // splat-body recording.
    {
        constexpr u32 kParticleCount = 4;
        const std::array<glm::vec4, kParticleCount> positions = {
            glm::vec4(0.0f, 0.0f, -1.0f, 1.0f), glm::vec4(0.2f, 0.0f, -1.2f, 1.0f),
            glm::vec4(-0.2f, 0.1f, -0.9f, 1.0f), glm::vec4(0.0f, -0.1f, -1.1f, 1.0f)
        };
        const std::array<glm::vec4, kParticleCount> velocities{};
        const std::array<u32, 8> counters = { kParticleCount, 0u, 0u, 0u, 0u, 0u, 0u, 0u };

        auto positionsBuffer = StorageBuffer::Create(static_cast<u32>(sizeof(positions)),
                                                     ShaderBindingLayout::SSBO_FLUID_POSITIONS);
        positionsBuffer->SetData(positions.data(), static_cast<u32>(sizeof(positions)));
        auto velocitiesBuffer = StorageBuffer::Create(static_cast<u32>(sizeof(velocities)),
                                                      ShaderBindingLayout::SSBO_FLUID_VELOCITIES);
        velocitiesBuffer->SetData(velocities.data(), static_cast<u32>(sizeof(velocities)));
        auto countersBuffer = StorageBuffer::Create(static_cast<u32>(sizeof(counters)),
                                                    ShaderBindingLayout::SSBO_FLUID_COUNTERS);
        countersBuffer->SetData(counters.data(), static_cast<u32>(sizeof(counters)));

        FluidRenderData draw{};
        draw.PositionsSSBOId = positionsBuffer->GetRHIHandle();
        draw.VelocitiesSSBOId = velocitiesBuffer->GetRHIHandle();
        draw.CountersSSBOId = countersBuffer->GetRHIHandle();
        draw.ParticleUpperBound = kParticleCount;
        draw.ParticleRadius = 0.1f;
        fluid->SetFrameDraws({ draw });
        ASSERT_TRUE(fluid->HasPendingDraws());

        RenderGraph graph;
        graph.SetTransientMaterializationEnabled(true);
        graph.AddNode(fluid);
        graph.SetFinalPass("FluidIntermediatesPass");
        graph.BuildFrameGraph();

        SubmitFrame([&]()
                    { graph.Execute(); });

        EXPECT_FALSE(fluid->HasPendingDraws()) << "Execute must CONSUME the draw list (one-shot contract)";
        EXPECT_FALSE(fluid->RanThisFrame()) << "without a scene-depth attachment the body must reject the frame";
    }

    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore)
        << "the raw-family bring-up and both gated graph paths must record zero stub hits";
}

// =============================================================================
// MEDIUM tenants (#691) — the multi-draw / multi-resolution /
// history-carrying passes. FinalRenderPass is deliberately absent (it needs
// the swapchain import — the FrameRenderCallback live bring-up slice).
// =============================================================================

// Bloom: threshold extract -> 4 progressive downsamples -> 4 additive tent
// upsamples -> composite, across the five graph-owned BloomMips scratch
// framebuffers (AllowSamePassReadWrite — each mip is rendered then sampled
// inside one Execute). The pass mutates the shared PostProcessUBO's TexelSize
// per mip via SetData mid-pass — arena-versioned addresses on Vulkan, so each
// draw reads the range minted for it (GL command ordering with no hazard
// tracking). Contract, two chains: a single bright blob spreads into a halo
// wider than itself (core saturated, ring outside the blob lit, far corner
// near-black and darker than the ring), and an all-black input stays black
// through the whole chain (threshold-of-black = 0, additive chain of zeros).
TEST_F(VulkanPassSuite, FluidSplatRangesMatchInlineDepthAndThickness)
{
    constexpr u32 kSize = 64;
    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    struct RestoreLever
    {
        Levers::Tristate Previous = Levers::VulkanParallelRecording();
        ~RestoreLever()
        {
            Levers::SetVulkanParallelRecording(Previous);
        }
    } restoreLever;
    auto fluid = Ref<FluidIntermediatesPass>::Create();
    FramebufferSpecification spec;
    spec.Width = spec.Height = kSize;
    fluid->Init(spec);
    fluid->SetupFramebuffer(kSize, kSize);
    fluid->SetEnabled(true);
    ASSERT_TRUE(fluid->IsReadyForExecution());
    auto sceneDepth = MakeSolidTexture(kSize, 255, 255, 255, 255);
    ASSERT_TRUE(sceneDepth);
    ShaderBindingLayout::CameraUBO camera{};
    camera.View = glm::mat4(1.0f);
    camera.Projection = glm::perspective(glm::radians(60.0f), 1.0f, 0.1f, 1000.0f);
    camera.ViewProjection = camera.Projection;
    camera.PrevViewProjection = camera.ViewProjection;
    auto cameraUpload = UniformBuffer::Create(sizeof(camera), ShaderBindingLayout::UBO_CAMERA);
    cameraUpload->SetData(&camera, sizeof(camera));
    const glm::vec4 velocity(0.0f);
    const std::array<u32, 8> counters{ 1u };
    auto velocities = StorageBuffer::Create(sizeof(velocity), ShaderBindingLayout::SSBO_FLUID_VELOCITIES);
    auto counts = StorageBuffer::Create(sizeof(counters), ShaderBindingLayout::SSBO_FLUID_COUNTERS);
    velocities->SetData(&velocity, sizeof(velocity));
    counts->SetData(counters.data(), sizeof(counters));
    std::array<Ref<StorageBuffer>, 3> positions;
    std::vector<FluidRenderData> draws;
    for (u32 range = 0; range < positions.size(); ++range)
    {
        const glm::vec4 position(-0.65f + static_cast<f32>(range) * 0.65f, 0.0f, -2.0f, 1.0f);
        positions[range] = StorageBuffer::Create(sizeof(position), ShaderBindingLayout::SSBO_FLUID_POSITIONS);
        positions[range]->SetData(&position, sizeof(position));
        FluidRenderData draw{};
        draw.PositionsSSBOId = positions[range]->GetRHIHandle();
        draw.VelocitiesSSBOId = velocities->GetRHIHandle();
        draw.CountersSSBOId = counts->GetRHIHandle();
        draw.ParticleUpperBound = 1;
        draw.ParticleRadius = 0.14f + static_cast<f32>(range) * 0.04f;
        draws.insert(draws.end(), 32, draw);
    }
    std::vector<f32> referenceDepth;
    TArray64<u8> referenceThickness;
    for (const auto lever : { Levers::Tristate::Off, Levers::Tristate::On })
    {
        Levers::SetVulkanParallelRecording(lever);
        VulkanFrameArena::Get().BeginFrame(0);
        fluid->SetFrameDraws(TArray64<FluidRenderData>(draws.data(), static_cast<i64>(draws.size())));
        RenderGraph graph;
        graph.SetTransientMaterializationEnabled(true);
        RGResourceDesc depthDesc;
        depthDesc.Kind = RGResourceHandle::Kind::Texture2D;
        depthDesc.Format = RGResourceFormat::RGBA8UNorm;
        depthDesc.Width = depthDesc.Height = kSize;
        graph.GetBlackboard().Scene.SceneDepthAttachment =
            graph.ImportTextureHandle(ResourceNames::SceneDepth, sceneDepth->GetRHIHandle(), depthDesc);
        graph.AddNode(fluid);
        graph.SetFinalPass("FluidIntermediatesPass");
        graph.BuildFrameGraph();
        SubmitFrame([&]
                    {
                        api.SetViewport(0, 0, kSize, kSize);
                        cameraUpload->Bind();
                        graph.Execute(); });
        ASSERT_TRUE(fluid->RanThisFrame());
        std::vector<f32> depth(kSize * kSize);
        TArray64<u8> thickness(kSize * kSize * 4);
        ASSERT_TRUE(api.ReadTextureImage(fluid->GetSmoothedDepthTextureID(), 0, RHI::Format::R32Float,
                                         depth.size() * sizeof(f32), depth.data()));
        ASSERT_TRUE(api.ReadTextureImage(fluid->GetThicknessTextureID(), 0, RHI::Format::RG16Float,
                                         thickness.Num(), thickness.GetData()));
        if (lever == Levers::Tristate::Off)
        {
            referenceDepth = depth;
            referenceThickness = thickness;
            EXPECT_GT(std::ranges::count_if(depth, [](f32 value)
                                            { return value > 0.5f; }),
                      100);
            EXPECT_TRUE(std::ranges::any_of(thickness, [](u8 value)
                                            { return value != 0; }));
        }
        else
        {
            ASSERT_EQ(depth.size(), referenceDepth.size());
            for (sizet i = 0; i < depth.size(); ++i)
                EXPECT_FLOAT_EQ(depth[i], referenceDepth[i]);
            EXPECT_EQ(thickness, referenceThickness);
            const auto stats = api.GetParallelRecordingStats();
            EXPECT_EQ(stats.Regions, 2u);
            EXPECT_EQ(stats.SecondariesExecuted, 6u);
            EXPECT_EQ(stats.MergeConflicts, 0u);
        }
    }
}

TEST_F(VulkanPassSuite, BloomSpreadsABrightBlobIntoAHaloAndKeepsBlackBlack)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    // Black field with an 8x8 white blob centred at (64, 64).
    const auto makeBlobTexture = [&](bool withBlob) -> Ref<Texture2D>
    {
        TArray64<u8> pixels(static_cast<sizet>(kSize) * kSize * 4, 0u);
        for (sizet i = 3; i < pixels.Num(); i += 4)
            pixels[i] = 255u;
        if (withBlob)
        {
            for (u32 y = 60; y < 68; ++y)
            {
                for (u32 x = 60; x < 68; ++x)
                {
                    const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
                    pixels[i + 0] = 255u;
                    pixels[i + 1] = 255u;
                    pixels[i + 2] = 255u;
                }
            }
        }
        TextureSpecification spec;
        spec.Width = kSize;
        spec.Height = kSize;
        spec.Format = ImageFormat::RGBA8;
        spec.GenerateMips = false;
        auto texture = Texture2D::Create(spec);
        if (texture)
            texture->SetData(pixels.GetData(), static_cast<u32>(pixels.Num()));
        return texture;
    };
    auto blobInput = makeBlobTexture(true);
    ASSERT_NE(blobInput, nullptr);
    auto blackInput = makeBlobTexture(false);
    ASSERT_NE(blackInput, nullptr);

    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));

    // Shared PostProcessUBO@7 + the CPU mirror the pass mutates per mip.
    PostProcessUBOData uboData{};
    uboData.BloomThreshold = 0.5f;
    uboData.BloomIntensity = 1.0f;
    uboData.TexelSizeX = 1.0f / static_cast<f32>(kSize);
    uboData.TexelSizeY = 1.0f / static_cast<f32>(kSize);
    uboData.InverseScreenWidth = 1.0f / static_cast<f32>(kSize);
    uboData.InverseScreenHeight = 1.0f / static_cast<f32>(kSize);
    auto postProcessUbo = UniformBuffer::Create(sizeof(PostProcessUBOData), 7);
    postProcessUbo->SetData(&uboData, sizeof(uboData));

    const auto runChain = [&](const Ref<Texture2D>& input) -> TArray64<u8>
    {
        TArray64<u8> rendered;

        RenderGraph graph;
        graph.SetTransientMaterializationEnabled(true);
        auto& blackboard = graph.GetBlackboard();

        RGResourceDesc fbDesc;
        fbDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        fbDesc.Format = RGResourceFormat::RGBA8UNorm;
        fbDesc.Width = kSize;
        fbDesc.Height = kSize;
        blackboard.Post.PostProcessColor =
            graph.DeclareTransientFramebuffer(ResourceNames::PostProcessColor, fbDesc);

        // The five bloom mips, halving from kSize/2 — the production recipe
        // (RenderPipeline's BloomMip block), pooled + RGBA16F.
        u32 mipW = kSize / 2u;
        u32 mipH = kSize / 2u;
        for (u32 i = 0; i < 5u && mipW >= 2u && mipH >= 2u; ++i)
        {
            RGResourceDesc mipDesc;
            mipDesc.Kind = RGResourceHandle::Kind::Framebuffer;
            mipDesc.Format = RGResourceFormat::RGBA16Float;
            mipDesc.Width = mipW;
            mipDesc.Height = mipH;
            mipDesc.DebugName = "BloomMip" + std::to_string(i);
            blackboard.Scratch.BloomMips[i] = graph.DeclareTransientFramebuffer(mipDesc.DebugName.ToView(), mipDesc);
            mipW /= 2u;
            mipH /= 2u;
        }

        FramebufferSpecification outputSpec;
        outputSpec.Width = kSize;
        outputSpec.Height = kSize;
        outputSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
        Ref<Framebuffer> outputFramebuffer = Framebuffer::Create(outputSpec);
        if (!outputFramebuffer)
        {
            ADD_FAILURE() << "bloom output framebuffer creation failed";
            return rendered;
        }
        blackboard.Post.BloomColor =
            graph.DeclareTransientFramebuffer(ResourceNames::BloomColor, fbDesc, outputFramebuffer);

        auto bloom = Ref<BloomRenderPass>::Create();
        FramebufferSpecification initSpec;
        initSpec.Width = kSize;
        initSpec.Height = kSize;
        initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
        bloom->Init(initSpec);
        bloom->SetEnabled(true);
        bloom->SetPostProcessUBO(postProcessUbo);
        bloom->SetPostProcessGPUData(&uboData); // Execute mutates TexelSize per mip through this

        auto producer = Ref<PatternProducerPass>::Create(input, blitShader);
        graph.AddNode(producer);
        graph.AddNode(bloom);
        graph.SetFinalPass("BloomPass");
        graph.BuildFrameGraph();

        SubmitFrame(
            [&]()
            {
                graph.Execute();

                auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
                RHI::Barrier toSampled{};
                toSampled.Resource = outputFramebuffer->GetColorAttachmentHandle(0);
                toSampled.Before = RHI::Access::ColorAttachmentWrite;
                toSampled.After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
            });

        EXPECT_TRUE(producer->DidDraw) << "bloom: the producer pass early-returned";
        EXPECT_TRUE(bloom->GetTarget()) << "bloom: Execute early-returned (input/output/mips/shader guard)";
        for (const auto& failure : graph.GetResolveFailures())
        {
            ADD_FAILURE() << "bloom resolve failure: pass='" << failure.PassName.ToView() << "' reason='" << failure.Reason.ToView()
                          << "' x" << failure.Count;
        }
        {
            auto& vkApi = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
            // producer + threshold + 4 downsamples + 4 upsamples + composite.
            EXPECT_EQ(vkApi.GetPreparedDrawsThisRecording(), 11u) << "bloom mip loop draw count";
            EXPECT_EQ(vkApi.GetDroppedDrawsThisRecording(), 0u);
        }

        auto* vkOutput = static_cast<VulkanFramebuffer*>(outputFramebuffer.Raw());
        if (!vkOutput->GetColorAttachmentImage(0)->GetData(rendered, 0))
            ADD_FAILURE() << "bloom output readback failed";
        return rendered;
    };

    const auto redAt = [kSize](const TArray64<u8>& img, u32 x, u32 y)
    { return static_cast<int>(img[(static_cast<sizet>(y) * kSize + x) * 4]); };

    const auto bloomed = runChain(blobInput);
    ASSERT_EQ(bloomed.Num(), static_cast<sizet>(kSize) * kSize * 4);
    EXPECT_GE(redAt(bloomed, 64, 64), 250) << "the blob core must stay saturated (scene + bloom)";
    const int halo = redAt(bloomed, 70, 64);
    EXPECT_GE(halo, 10) << "2 px outside the blob the additive upsample chain must have spread energy";
    const int farCorner = redAt(bloomed, 120, 120);
    EXPECT_LE(farCorner, 12) << "the far corner sits outside the tent chain's reach";
    EXPECT_GT(halo, farCorner + 5) << "the halo must decay with distance from the blob";

    const auto black = runChain(blackInput);
    ASSERT_EQ(black.Num(), static_cast<sizet>(kSize) * kSize * 4);
    int maxBlack = 0;
    for (sizet i = 0; i < black.Num(); i += 4)
    {
        maxBlack = std::max(maxBlack, static_cast<int>(black[i]));
        maxBlack = std::max(maxBlack, static_cast<int>(black[i + 1]));
        maxBlack = std::max(maxBlack, static_cast<int>(black[i + 2]));
    }
    EXPECT_LE(maxBlack, 2) << "a black input must pass the threshold + additive chain as black";

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), 0u);
}

// =============================================================================
// SSAO: full tenant (#691 — promoted from the raw-texture stub floor
// the moment the raw-handle family gained its Vulkan arm, exactly as the
// floor's embedded instruction demanded). Init creates the 4x4 RG16F
// rotation-noise texture through that family for real — CreateTexture2DHandle
// + UploadTextureSubImage2D + SetTextureFilter + SetTextureWrap — inside a
// recording bracket, because the sub-image upload is the frame-command-buffer
// staged path (GL's command-ordered semantics; outside a bracket it
// warn-drops). The Nearest/Repeat the pass sets lands in the image-info
// registry, which IS what the heap-off BindTexture derives the bind-time
// sampler from — while the EXPLICIT RHI::SamplerDesc argument the pass also
// passes remains dropped on this route (heap OFF: BindTextureOrOffsetImpl's
// fallback discards it; heap ON: pipelines carry the single
// DefaultEmbeddedSampler). That per-binding embedded-sampler gap is
// unchanged by this promotion; here the two sources happen to agree.
//
// Chain contract (uniform inputs => analytic AO): depth is a constant ~0.502
// plane and the solid-zero normals octDecode to the +Z view normal, so every
// in-bounds spiral tap reconstructs to the SAME view depth as its center —
// toSample ⟂ normal, ndotv = 0, zero occlusion — and the raw pass must write
// AO = 1.0, which the bilateral blur of a constant field preserves. The
// half-res blur result is then CopyImageSubData'd into the imported RG16F AO
// output (format-matched to the blur attachment), whose pre-seeded ZEROS are
// what prove the copy landed. Instruments: exactly the 2 half-res draws,
// none dropped, zero resolve failures, zero stub hits end to end, zero
// validation errors in teardown.
// =============================================================================
TEST_F(VulkanPassSuite, SsaoRunsBothHalfResDrawsAndCopiesUnoccludedAOThroughTheGraph)
{
    constexpr u32 kSize = 128;
    constexpr u32 kHalf = kSize / 2;
    VulkanFrameArena::Get().BeginFrame(0);

    auto depthTexture = MakeSolidTexture(kSize, 128, 128, 128, 255);
    ASSERT_NE(depthTexture, nullptr);
    auto normalTexture = MakeSolidTexture(kSize, 0, 0, 0, 255);
    ASSERT_NE(normalTexture, nullptr);

    // Half-res RG16F AO output, zero-seeded: half-res because the pass copies
    // a kHalf x kHalf region (its production AOBuffer contract), RG16F
    // because vkCmdCopyImage needs size-compatible texels with the blur
    // attachment, and zeros so the readback proves the copy replaced them.
    Ref<Texture2D> aoOutput;
    {
        TextureSpecification aoSpec;
        aoSpec.Width = kHalf;
        aoSpec.Height = kHalf;
        aoSpec.Format = ImageFormat::RG16F;
        aoSpec.GenerateMips = false;
        aoOutput = Texture2D::Create(aoSpec);
        ASSERT_NE(aoOutput, nullptr);
        // Facade client contract for the 16F formats: f32 PER CHANNEL (the
        // GL driver converts; this backend converts CPU-side) — 8 bytes per
        // RG16F texel, not the native 4. Zeros are zeros in either width.
        TArray64<u8> zeros(static_cast<sizet>(kHalf) * kHalf * 2u * sizeof(f32), 0u);
        aoOutput->SetData(zeros.GetData(), static_cast<u32>(zeros.Num()));
    }

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    auto ssao = Ref<SSAORenderPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    // Init inside a recording bracket — see the tenant header.
    SubmitFrame([&]()
                { ssao->Init(initSpec); });

    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore)
        << "the noise-import calls (CreateTexture2DHandle + UploadTextureSubImage2D + "
           "SetTextureFilter/Wrap) must not fall through to a stub anymore";
    ASSERT_TRUE(ssao->IsReadyForExecution())
        << "a valid raw noise handle + compiled SSAO shaders must gate execution ON";

    PostProcessSettings settings{};
    settings.SSAOEnabled = true;
    settings.ActiveAOTechnique = AOTechnique::SSAO;
    ssao->SetSettings(settings);
    SSAOUBOData ssaoData{};
    // A real projection pair: the shader reconstructs view positions through
    // u_InverseProjection and projects the AO radius through u_Projection.
    // (The analytic contract — zero occlusion on a constant-depth plane —
    // holds for any invertible projection; a genuine perspective keeps the
    // tenant on the production math.)
    ssaoData.Projection = glm::perspective(glm::radians(45.0f), 1.0f, 0.1f, 1000.0f);
    ssaoData.InverseProjection = glm::inverse(ssaoData.Projection);
    auto ssaoUbo = UniformBuffer::Create(sizeof(SSAOUBOData), 9);
    ssaoUbo->SetData(&ssaoData, sizeof(ssaoData));
    ssao->SetSSAOUBO(ssaoUbo, &ssaoData);

    RenderGraph graph;
    graph.SetTransientMaterializationEnabled(true);
    auto& blackboard = graph.GetBlackboard();

    RGResourceDesc importDesc;
    importDesc.Kind = RGResourceHandle::Kind::Texture2D;
    importDesc.Format = RGResourceFormat::RGBA8UNorm;
    importDesc.Width = kSize;
    importDesc.Height = kSize;
    blackboard.Scene.SceneDepth =
        graph.ImportTextureHandle(ResourceNames::SceneDepth, depthTexture->GetRHIHandle(), importDesc);
    blackboard.Scene.SceneNormals =
        graph.ImportTextureHandle(ResourceNames::SceneNormals, normalTexture->GetRHIHandle(), importDesc);

    RGResourceDesc aoDesc;
    aoDesc.Kind = RGResourceHandle::Kind::Texture2D;
    aoDesc.Format = RGResourceFormat::RG16Float;
    aoDesc.Width = kHalf;
    aoDesc.Height = kHalf;
    blackboard.AO.AOBuffer = graph.ImportTextureHandle(ResourceNames::AOBuffer, aoOutput->GetRHIHandle(), aoDesc);

    RGResourceDesc scratchDesc;
    scratchDesc.Kind = RGResourceHandle::Kind::Framebuffer;
    scratchDesc.Format = RGResourceFormat::RG16Float;
    scratchDesc.Width = kHalf;
    scratchDesc.Height = kHalf;
    scratchDesc.DebugName = "SSAORaw";
    blackboard.Scratch.SSAORaw = graph.DeclareTransientFramebuffer("SSAORaw", scratchDesc);
    scratchDesc.DebugName = std::string(ResourceNames::SSAOBlur);
    blackboard.Scratch.SSAOBlur = graph.DeclareTransientFramebuffer(ResourceNames::SSAOBlur, scratchDesc);

    graph.AddNode(ssao);
    graph.SetFinalPass("SSAOPass");
    graph.BuildFrameGraph();

    SubmitFrame(
        [&]()
        {
            graph.Execute();

            // TRANSFER_DST after the pass's final CopyImageSubData; GetData's
            // one-shot readback assumes the SHADER_READ_ONLY steady state
            // (the GTAO tenant's pattern).
            RHI::Barrier toSampled{};
            toSampled.Resource = aoOutput->GetRHIHandle();
            toSampled.Before = RHI::Access::TransferWrite;
            toSampled.After = RHI::Access::ShaderSampleRead;
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
        });

    EXPECT_TRUE(ssao->GetTarget()) << "ready SSAO must run through to the blur target";
    for (const auto& failure : graph.GetResolveFailures())
    {
        ADD_FAILURE() << "SSAO resolve failure: pass='" << failure.PassName.ToView() << "' reason='" << failure.Reason.ToView()
                      << "' x" << failure.Count;
    }
    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 2u)
        << "raw SSAO + bilateral blur — exactly the two half-res draws";
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u) << "a draw dropped silently";
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore)
        << "the whole chain (noise bind + 2 draws + CopyImageSubData) must record without a stub";

    TArray64<u8> aoBytes;
    ASSERT_TRUE(aoOutput->GetData(aoBytes, 0)) << "AO readback failed";
    ASSERT_EQ(aoBytes.Num(), static_cast<sizet>(kHalf) * kHalf * 4u); // RG16F: 4 bytes/texel
    const auto aoAt = [&](u32 x, u32 y)
    {
        const sizet i = (static_cast<sizet>(y) * kHalf + x) * 4u;
        const u16 half = static_cast<u16>(aoBytes[i]) | static_cast<u16>(static_cast<u16>(aoBytes[i + 1u]) << 8u);
        return HalfToFloat(half);
    };
    // Uniform depth + camera-facing normals => zero occlusion: the copy must
    // have replaced the pre-seeded zeros with AO = 1.0 (half-exact). Sampled
    // on a grid, not just the centre — a blur cannot manufacture occlusion
    // out of a constant field, so any dip is a real chain break.
    for (u32 y = 8; y < kHalf; y += 16)
    {
        for (u32 x = 8; x < kHalf; x += 16)
        {
            const f32 ao = aoAt(x, y);
            EXPECT_GE(ao, 0.9f) << "unoccluded flat field must stay open at (" << x << "," << y << ")";
            EXPECT_LE(ao, 1.01f) << "AO is a [0,1] visibility at (" << x << "," << y << ")";
        }
    }
}

// =============================================================================
// SelectionOutline: JFA init (the suite's first INTEGER-sampler consumer —
// isampler2D over an imported R32I entity-ID stand-in, read with texelFetch,
// so the pipeline's linear embedded sampler is never used to filter) -> two
// ping-pong flood iterations across the RGBA32F JFAPing/JFAPong scratch pair
// (AllowSamePassReadWrite) -> composite. The UBO@29 step value changes per
// flood iteration mid-pass (arena-versioned SetData).
//
// Contract: a selected 32x32 id blob yields a ring of the configured colour
// straddling its boundary — pure outline 1 px outside the edge, scene
// passthrough deep inside the blob and far outside it — and with an empty
// selection the pass contributes nothing (GetTarget null, producer-only
// draw count).
// =============================================================================
TEST_F(VulkanPassSuite, SelectionOutlineRingsTheSelectedBlobAndIdlesWithoutSelection)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    // Entity-ID stand-in: R32I, id 7 in [48, 80)^2, -1 elsewhere (the
    // engine's "no entity" sentinel).
    Ref<Texture2D> entityTexture;
    {
        std::vector<i32> ids(static_cast<sizet>(kSize) * kSize, -1);
        for (u32 y = 48; y < 80; ++y)
            for (u32 x = 48; x < 80; ++x)
                ids[static_cast<sizet>(y) * kSize + x] = 7;
        TextureSpecification spec;
        spec.Width = kSize;
        spec.Height = kSize;
        spec.Format = ImageFormat::R32I;
        spec.GenerateMips = false;
        entityTexture = Texture2D::Create(spec);
        ASSERT_NE(entityTexture, nullptr);
        entityTexture->SetData(ids.data(), static_cast<u32>(ids.size() * sizeof(i32)));
    }

    auto sceneInput = MakeSolidTexture(kSize, 90, 90, 90, 255);
    ASSERT_NE(sceneInput, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));

    const auto runChain = [&](std::span<const i32> selectedIds, u32& preparedDraws,
                              bool& targetValid) -> TArray64<u8>
    {
        TArray64<u8> rendered;

        RenderGraph graph;
        graph.SetTransientMaterializationEnabled(true);
        auto& blackboard = graph.GetBlackboard();

        RGResourceDesc fbDesc;
        fbDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        fbDesc.Format = RGResourceFormat::RGBA8UNorm;
        fbDesc.Width = kSize;
        fbDesc.Height = kSize;
        blackboard.Post.PostProcessColor =
            graph.DeclareTransientFramebuffer(ResourceNames::PostProcessColor, fbDesc);

        RGResourceDesc entityDesc;
        entityDesc.Kind = RGResourceHandle::Kind::Texture2D;
        entityDesc.Format = RGResourceFormat::R32Int;
        entityDesc.Width = kSize;
        entityDesc.Height = kSize;
        blackboard.Scene.SceneEntityID =
            graph.ImportTextureHandle(ResourceNames::SceneEntityID, entityTexture->GetRHIHandle(), entityDesc);

        // JFA scratch pair — full-res RGBA32F, the production recipe.
        RGResourceDesc jfaDesc;
        jfaDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        jfaDesc.Format = RGResourceFormat::RGBA32Float;
        jfaDesc.Width = kSize;
        jfaDesc.Height = kSize;
        jfaDesc.DebugName = "JFAPing";
        blackboard.Scratch.JFAPing = graph.DeclareTransientFramebuffer("JFAPing", jfaDesc);
        jfaDesc.DebugName = "JFAPong";
        blackboard.Scratch.JFAPong = graph.DeclareTransientFramebuffer("JFAPong", jfaDesc);

        FramebufferSpecification outputSpec;
        outputSpec.Width = kSize;
        outputSpec.Height = kSize;
        outputSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
        Ref<Framebuffer> outputFramebuffer = Framebuffer::Create(outputSpec);
        if (!outputFramebuffer)
        {
            ADD_FAILURE() << "selection-outline output framebuffer creation failed";
            return rendered;
        }
        blackboard.Post.SelectionOutlineColor =
            graph.DeclareTransientFramebuffer(ResourceNames::SelectionOutlineColor, fbDesc, outputFramebuffer);

        auto outline = Ref<SelectionOutlineRenderPass>::Create();
        FramebufferSpecification initSpec;
        initSpec.Width = kSize;
        initSpec.Height = kSize;
        initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
        outline->Init(initSpec);
        outline->SetEnabled(true);
        outline->SetSelectedEntityIDs(selectedIds);
        outline->SetOutlineColor(glm::vec4(0.0f, 1.0f, 0.0f, 1.0f));
        // Width 6 -> smoothstep band inner 0.012 / outer 0.024 UV (1.5-3 px at
        // 128) — inside the default 2-pass JFA's 3-texel propagation reach.
        outline->SetOutlineWidth(6);

        auto producer = Ref<PatternProducerPass>::Create(sceneInput, blitShader);
        graph.AddNode(producer);
        graph.AddNode(outline);
        graph.SetFinalPass("SelectionOutlinePass");
        graph.BuildFrameGraph();

        SubmitFrame(
            [&]()
            {
                graph.Execute();

                auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
                RHI::Barrier toSampled{};
                toSampled.Resource = outputFramebuffer->GetColorAttachmentHandle(0);
                toSampled.Before = RHI::Access::ColorAttachmentWrite;
                toSampled.After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
            });

        EXPECT_TRUE(producer->DidDraw);
        for (const auto& failure : graph.GetResolveFailures())
        {
            ADD_FAILURE() << "selection-outline resolve failure: pass='" << failure.PassName.ToView() << "' reason='"
                          << failure.Reason.ToView() << "' x" << failure.Count;
        }
        {
            auto& vkApi = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
            preparedDraws = static_cast<u32>(vkApi.GetPreparedDrawsThisRecording());
            EXPECT_EQ(vkApi.GetDroppedDrawsThisRecording(), 0u);
        }
        targetValid = outline->GetTarget() != nullptr;

        if (targetValid)
        {
            auto* vkOutput = static_cast<VulkanFramebuffer*>(outputFramebuffer.Raw());
            if (!vkOutput->GetColorAttachmentImage(0)->GetData(rendered, 0))
                ADD_FAILURE() << "selection-outline readback failed";
        }
        return rendered;
    };

    // --- selected blob: outline ring straddles the boundary ------------------
    const std::array<i32, 1> selected = { 7 };
    u32 draws = 0;
    bool hasTarget = false;
    const auto ringed = runChain(std::span<const i32>(selected), draws, hasTarget);
    EXPECT_TRUE(hasTarget) << "a live selection must produce the outline target";
    // producer + JFA init + 2 flood iterations + composite.
    EXPECT_EQ(draws, 5u);
    ASSERT_EQ(ringed.Num(), static_cast<sizet>(kSize) * kSize * 4);
    const auto px = [&](const TArray64<u8>& img, u32 x, u32 y)
    {
        const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
        return std::array<int, 3>{ img[i], img[i + 1], img[i + 2] };
    };
    const auto ringPx = px(ringed, 64, 47); // 1 px outside the blob's top edge (dist 1 px -> alpha 1)
    EXPECT_LE(ringPx[0], 20) << "the ring must be the configured pure green";
    EXPECT_GE(ringPx[1], 235) << "the ring must be the configured pure green";
    EXPECT_LE(ringPx[2], 20) << "the ring must be the configured pure green";
    const auto innerPx = px(ringed, 64, 64); // blob centre: 16 px from every edge, far past the band
    EXPECT_GE(innerPx[0], 85);
    EXPECT_LE(innerPx[0], 95);
    EXPECT_GE(innerPx[1], 85) << "deep inside the blob the scene must pass through (no fill)";
    EXPECT_LE(innerPx[1], 95);
    const auto farPx = px(ringed, 16, 16); // far outside the JFA propagation reach
    EXPECT_GE(farPx[0], 85);
    EXPECT_LE(farPx[1], 95) << "far from the blob the scene must pass through";

    // --- empty selection: the pass idles -------------------------------------
    u32 idleDraws = 0;
    bool idleTarget = true;
    (void)runChain(std::span<const i32>{}, idleDraws, idleTarget);
    EXPECT_FALSE(idleTarget) << "SelectedCount == 0 must report no target (the pass's own contract)";
    EXPECT_EQ(idleDraws, 1u) << "only the producer may draw with an empty selection";

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), 0u);
}

// =============================================================================
// Cloudscape: three draws at two resolutions — half-res raymarch into
// CloudsRaw, half-res temporal resolve into CloudsResolved (history extract
// declared on it, the TAA sink pattern at half res), full-res depth-aware
// composite — plus the pass-owned noise field: two 3D textures + a 2D
// weather map (Texture3D has no CPU upload path BY DESIGN — production
// generates the field in compute — so the stand-ins are filled with UNIFORM
// values via the facade's transfer clears, which is exactly enough for the
// density math: coverage/type come from the weather map, the base-noise
// remap yields a constant ~0.73 shape, and detail erosion is disabled via
// Field.z = 0).
//
// Contract — the documented FLOOR: executes clean (4 draws, zero stubs,
// zero validation errors), the history extract actually copied (the sink
// valid-flag flips), and clouds render SOMETHING against the sky-blue input
// — the camera looks straight up at the layer, so the composite must differ
// from the input at the zenith and vary across the frame (slant paths + the
// per-pixel IGN jitter make uniformity impossible). A stronger contract
// would need an unjittered, single-step march over the uniform medium so the
// slab path length per pixel becomes closed-form (inscatter/transmittance as
// exact functions of view angle) — that requires a jitter kill-switch the
// shader does not expose today.
// =============================================================================
TEST_F(VulkanPassSuite, CloudscapeRendersCloudsAgainstTheSkyAndExtractsHistory)
{
    constexpr u32 kSize = 128;
    constexpr u32 kHalf = (kSize + 1u) / 2u;
    VulkanFrameArena::Get().BeginFrame(0);

    auto skyInput = MakeSolidTexture(kSize, 90, 140, 220, 255);
    ASSERT_NE(skyInput, nullptr);
    auto depthTexture = MakeSolidTexture(kSize, 255, 255, 255, 255); // depth 1.0 = sky everywhere
    ASSERT_NE(depthTexture, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));

    // Pass-owned noise field stand-ins. Values chosen against the
    // CloudscapeCommon density math: weather.r 0.86 passes the coverage
    // smoothstep at 1, base noise r 0.78 vs the g/b/a FBM floor 0.20 remaps
    // to a ~0.73 constant shape, zeroed detail + Field.z = 0 disables the
    // erosion term entirely.
    Texture3DSpecification noiseSpec;
    noiseSpec.Width = 8;
    noiseSpec.Height = 8;
    noiseSpec.Depth = 8;
    noiseSpec.Format = Texture3DFormat::RGBA8;
    noiseSpec.Repeat = true;
    auto baseNoise = Texture3D::Create(noiseSpec);
    ASSERT_NE(baseNoise, nullptr);
    auto detailNoise = Texture3D::Create(noiseSpec);
    ASSERT_NE(detailNoise, nullptr);
    // The weather map is the one CPU-uploadable field input, so it carries
    // the spatial structure: vertical coverage stripes alternating between
    // solidly cloudy (230 -> coverage 1 after the smoothstep) and genuinely
    // clear (30, below the 0.28 low edge -> sky gap). A UNIFORM opaque deck
    // is ambient-dominated and angle-independent — legitimately flat — so
    // the non-uniformity floor needs the field itself to vary.
    Ref<Texture2D> weatherMap;
    {
        constexpr u32 kWeatherSize = 4;
        TArray64<u8> weather(static_cast<sizet>(kWeatherSize) * kWeatherSize * 4);
        for (u32 y = 0; y < kWeatherSize; ++y)
        {
            for (u32 x = 0; x < kWeatherSize; ++x)
            {
                const u8 coverage = (x % 2u == 0u) ? 230u : 30u;
                const sizet i = (static_cast<sizet>(y) * kWeatherSize + x) * 4;
                weather[i + 0] = coverage;
                weather[i + 1] = 128u; // type blend
                weather[i + 2] = 0u;   // wetness
                weather[i + 3] = 255u;
            }
        }
        TextureSpecification spec;
        spec.Width = kWeatherSize;
        spec.Height = kWeatherSize;
        spec.Format = ImageFormat::RGBA8;
        spec.GenerateMips = false;
        weatherMap = Texture2D::Create(spec);
        ASSERT_NE(weatherMap, nullptr);
        weatherMap->SetData(weather.GetData(), static_cast<u32>(weather.Num()));
    }

    // Camera looking straight UP (+Y) from (4000, 0, 4000): every ray pierces
    // the [1500, 4000] m layer, and the xz footprint at cloud altitude lands
    // INSIDE the positive weather-map extent (uv ~0.2..0.8 at 1/8000 map
    // scale — the embedded sampler clamps, so a footprint straddling uv 0
    // would flatten the left half onto one texel column).
    const glm::vec3 kEye(4000.0f, 0.0f, 4000.0f);
    const glm::mat4 projection = glm::perspectiveRH_NO(glm::radians(90.0f), 1.0f, 0.1f, 100.0f);
    const glm::mat4 view = glm::lookAtRH(kEye, kEye + glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
    const glm::mat4 viewProjection = projection * view;

    UBOStructures::CameraUBO cameraData{};
    cameraData.ViewProjection = viewProjection;
    cameraData.View = view;
    cameraData.Projection = projection;
    cameraData.Position = kEye;
    cameraData.PrevViewProjection = viewProjection;
    cameraData.RenderOrigin = glm::vec3(0.0f);
    auto cameraUbo = UniformBuffer::Create(UBOStructures::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    cameraUbo->SetData(&cameraData, UBOStructures::CameraUBO::GetSize());

    MotionBlurUBOData motionData{};
    motionData.InverseViewProjection = glm::inverse(viewProjection);
    motionData.PrevViewProjection = viewProjection;
    auto motionUbo = UniformBuffer::Create(sizeof(MotionBlurUBOData), 8);
    motionUbo->SetData(&motionData, sizeof(motionData));

    auto cloudscape = Ref<CloudscapeRenderPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    cloudscape->Init(initSpec);
    cloudscape->SetEnabled(true);
    cloudscape->SetCameraUBO(cameraUbo);
    cloudscape->SetNoiseTextures(baseNoise->GetRHIHandle(), detailNoise->GetRHIHandle(),
                                 weatherMap->GetRHIHandle());
    cloudscape->SetHistory({}, false); // first frame: no history, Misc.x forced 0

    UBOStructures::CloudscapeUBO cloudData{};
    cloudData.Layer = glm::vec4(1500.0f, 4000.0f, 1.0f / 2500.0f, 1.0f);
    cloudData.Field = glm::vec4(0.9f, 0.5f, 0.0f, 0.0f); // dense coverage, NO detail erosion
    cloudData.Wind = glm::vec4(0.0f);
    // Map extent 8000 m: the camera's cloud-altitude footprint spans ~2.5
    // weather texels, so the stripes above land across the frame.
    cloudData.Map = glm::vec4(1.0f / 8000.0f, 32.0f, 4.0f, 0.6f);
    cloudData.Light = glm::vec4(1.0f, 1.0f, 0.5f, 1.0f);
    cloudData.Misc = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f); // blend 0, enabled 1
    cloudData.SunDirection = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
    cloudData.SunColor = glm::vec4(1.0f, 1.0f, 1.0f, 0.0f);
    cloudData.Ambient = glm::vec4(0.4f, 0.5f, 0.7f, 0.0f);
    cloudscape->SetUBOData(cloudData);
    cloudscape->UploadAndBindUBO(); // production uploads pre-graph (UploadExecutionState)

    // Half-res history sink target (the CloudsResolved copy destination).
    TextureSpecification historySpec;
    historySpec.Width = kHalf;
    historySpec.Height = kHalf;
    historySpec.Format = ImageFormat::RGBA16F;
    historySpec.GenerateMips = false;
    auto historyTexture = Texture2D::Create(historySpec);
    ASSERT_NE(historyTexture, nullptr);
    bool historyValid = false;

    RenderGraph graph;
    graph.SetTransientMaterializationEnabled(true);
    auto& blackboard = graph.GetBlackboard();

    RGResourceDesc fbDesc;
    fbDesc.Kind = RGResourceHandle::Kind::Framebuffer;
    fbDesc.Format = RGResourceFormat::RGBA8UNorm;
    fbDesc.Width = kSize;
    fbDesc.Height = kSize;
    blackboard.Post.PostProcessColor =
        graph.DeclareTransientFramebuffer(ResourceNames::PostProcessColor, fbDesc);

    RGResourceDesc importDesc;
    importDesc.Kind = RGResourceHandle::Kind::Texture2D;
    importDesc.Format = RGResourceFormat::RGBA8UNorm;
    importDesc.Width = kSize;
    importDesc.Height = kSize;
    blackboard.Scene.SceneDepth =
        graph.ImportTextureHandle(ResourceNames::SceneDepth, depthTexture->GetRHIHandle(), importDesc);

    RGResourceDesc halfDesc;
    halfDesc.Kind = RGResourceHandle::Kind::Framebuffer;
    halfDesc.Format = RGResourceFormat::RGBA16Float;
    halfDesc.Width = kHalf;
    halfDesc.Height = kHalf;
    halfDesc.DebugName = std::string(ResourceNames::CloudsRaw);
    blackboard.Scratch.CloudsRaw = graph.DeclareTransientFramebuffer(ResourceNames::CloudsRaw, halfDesc);
    halfDesc.DebugName = std::string(ResourceNames::CloudsResolved);
    blackboard.Scratch.CloudsResolved = graph.DeclareTransientFramebuffer(ResourceNames::CloudsResolved, halfDesc);

    graph.RegisterHistoryTextureSink(ResourceNames::CloudsHistory, historyTexture->GetRHIHandle(), kHalf, kHalf,
                                     &historyValid);

    FramebufferSpecification outputSpec;
    outputSpec.Width = kSize;
    outputSpec.Height = kSize;
    outputSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    Ref<Framebuffer> outputFramebuffer = Framebuffer::Create(outputSpec);
    ASSERT_TRUE(outputFramebuffer);
    blackboard.Post.CloudsColor =
        graph.DeclareTransientFramebuffer(ResourceNames::CloudsColor, fbDesc, outputFramebuffer);

    auto producer = Ref<PatternProducerPass>::Create(skyInput, blitShader);
    graph.AddNode(producer);
    graph.AddNode(cloudscape);
    graph.SetFinalPass("CloudscapePass");
    graph.BuildFrameGraph();

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    SubmitFrame(
        [&]()
        {
            // Fill the noise stand-ins with their uniform values through the
            // facade's transfer clears (exact per-layout-run transitions),
            // then move each to the sampled layout its descriptor bakes.
            RenderCommand::ClearTextureFloat(baseNoise->GetRHIHandle(), 0u,
                                             glm::vec4(0.78f, 0.20f, 0.20f, 0.20f));
            RenderCommand::ClearTextureFloat(detailNoise->GetRHIHandle(), 0u, glm::vec4(0.0f));
            for (const RHI::ResourceHandle volume : { baseNoise->GetRHIHandle(), detailNoise->GetRHIHandle() })
            {
                RHI::Barrier toSampled{};
                toSampled.Resource = volume;
                toSampled.Before = RHI::Access::TransferWrite;
                toSampled.After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
            }

            graph.Execute();

            RHI::Barrier toSampled{};
            toSampled.Resource = outputFramebuffer->GetColorAttachmentHandle(0);
            toSampled.Before = RHI::Access::ColorAttachmentWrite;
            toSampled.After = RHI::Access::ShaderSampleRead;
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
        });

    EXPECT_TRUE(producer->DidDraw);
    EXPECT_TRUE(cloudscape->GetTarget()) << "cloudscape Execute early-returned (input/scratch/depth guard)";
    for (const auto& failure : graph.GetResolveFailures())
    {
        ADD_FAILURE() << "cloudscape resolve failure: pass='" << failure.PassName.ToView() << "' reason='" << failure.Reason.ToView()
                      << "' x" << failure.Count;
    }
    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 4u) << "producer + raymarch + resolve + composite";
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);
    EXPECT_TRUE(historyValid) << "the CloudsResolved -> CloudsHistory extract must have copied (sink flag)";

    TArray64<u8> rendered;
    auto* vkOutput = static_cast<VulkanFramebuffer*>(outputFramebuffer.Raw());
    ASSERT_TRUE(vkOutput->GetColorAttachmentImage(0)->GetData(rendered, 0));
    ASSERT_EQ(rendered.Num(), static_cast<sizet>(kSize) * kSize * 4);

    // Clouds must have changed the zenith away from the sky-blue input...
    const auto px = [&](u32 x, u32 y)
    {
        const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
        return std::array<int, 3>{ rendered[i], rendered[i + 1], rendered[i + 2] };
    };
    const auto centre = px(64, 64);
    const int centreDelta =
        std::abs(centre[0] - 90) + std::abs(centre[1] - 140) + std::abs(centre[2] - 220);
    EXPECT_GE(centreDelta, 30) << "an opaque deck straight overhead must not pass the sky through";
    // ...and the frame must not be UNIFORM: the striped weather field must
    // put both cloud deck AND clear-sky gaps on screen (observed: a
    // saturated deck at ~255 with sky-blue stripes — scan the whole frame,
    // a sparse probe grid can sit entirely on the deck).
    int minR = 255;
    int maxR = 0;
    for (sizet i = 0; i < rendered.Num(); i += 4)
    {
        const int r = rendered[i];
        minR = std::min(minR, r);
        maxR = std::max(maxR, r);
    }
    EXPECT_GE(maxR - minR, 30)
        << "the striped weather coverage must render cloud deck AND clear-sky gaps (uniform veil = dead "
           "density/weather path)";

    EXPECT_EQ(api.GetUnimplementedStubHitCount(), 0u);
}

// =============================================================================
// Fog: two draws — half-res evaluation into FogHalfRes (AllowSamePassReadWrite
// write-then-sample) + full-res bilateral upsample/composite — on the
// ANALYTIC path, with the froxel fallback pinned the production way: a real
// VolumetricFogPass is attached via SetVolumetricFogPass but never added to
// the graph, so FogRenderPass::Execute sees RanThisFrame() == false and
// calls UploadDisabledUBO() (FroxelFogData@46 zeroed, enabled 0). The
// DependsOnPass("VolumetricFogPass") edge dangles harmlessly (no such node —
// tryAddDerivedDependency simply adds no edge).
//
// Contract, three chains over a mid-gray input with uniform far-plane depth:
// density 0.05 EXPONENTIAL red fog fully fogs the far field (centre pixel ~
// fogColor: factor 1 - exp(-5) = 0.993), and density 0 is an exact
// passthrough (transmittance 1, inscatter 0) — so a fog that never applies,
// or always applies, fails one side.
//
// The third chain is the water surface (issue #1721). Water writes no scene
// depth, so the fog takes the nearer of the scene depth and the depth the
// water pass captured (TEX_UNDERWATER_WATER_DEPTH). With a captured surface
// 0.2 m in front of the same far field, the same density fogs almost nothing
// (factor 1 - exp(-0.05 * 0.2) = 0.01). The first two chains state that no
// water was drawn: the capture is a renderer-global handle, and a chain that
// left it to chance would read whatever an earlier test published.
// =============================================================================
TEST_F(VulkanPassSuite, FogFogsTheFarFieldAnalyticallyAndPassesThroughAtZeroDensity)
{
    constexpr u32 kSize = 128;
    constexpr u32 kHalf = (kSize + 1u) / 2u;
    VulkanFrameArena::Get().BeginFrame(0);

    auto grayInput = MakeSolidTexture(kSize, 128, 128, 128, 255);
    ASSERT_NE(grayInput, nullptr);
    auto depthTexture = MakeSolidTexture(kSize, 255, 255, 255, 255); // far plane everywhere
    ASSERT_NE(depthTexture, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));

    // Identity view at the origin; both fog shaders read the full 288-byte
    // CameraMatrices block, the depth reconstruction reads MotionBlurUBO@8.
    const glm::mat4 projection = glm::perspectiveRH_NO(glm::radians(90.0f), 1.0f, 0.1f, 100.0f);
    UBOStructures::CameraUBO cameraData{};
    cameraData.ViewProjection = projection;
    cameraData.View = glm::mat4(1.0f);
    cameraData.Projection = projection;
    cameraData.Position = glm::vec3(0.0f);
    cameraData.PrevViewProjection = projection;
    cameraData.RenderOrigin = glm::vec3(0.0f);
    auto cameraUbo = UniformBuffer::Create(UBOStructures::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    cameraUbo->SetData(&cameraData, UBOStructures::CameraUBO::GetSize());
    MotionBlurUBOData motionData{};
    motionData.InverseViewProjection = glm::inverse(projection);
    motionData.PrevViewProjection = projection;
    auto motionUbo = UniformBuffer::Create(sizeof(MotionBlurUBOData), 8);
    motionUbo->SetData(&motionData, sizeof(motionData));
    auto postProcessUbo = UniformBuffer::Create(sizeof(PostProcessUBOData), 7);
    PostProcessUBOData postData{};
    postProcessUbo->SetData(&postData, sizeof(postData));
    FogVolumesUBOData fogVolumes{}; // count 0 — no local volumes
    auto fogVolumesUbo = UniformBuffer::Create(sizeof(FogVolumesUBOData), ShaderBindingLayout::UBO_FOG_VOLUMES);
    fogVolumesUbo->SetData(&fogVolumes, sizeof(fogVolumes));
    auto fogUbo = UniformBuffer::Create(sizeof(FogUBOData), ShaderBindingLayout::UBO_FOG);

    // The froxel provider, Init'd but never graphed: RanThisFrame() stays
    // false, so the fog pass exercises the UploadDisabledUBO fallback.
    auto froxel = Ref<VolumetricFogPass>::Create();
    {
        FramebufferSpecification froxelSpec;
        froxelSpec.Width = kSize;
        froxelSpec.Height = kSize;
        froxel->Init(froxelSpec);
    }

    // The fog shader still DECLARES the froxel sampler3D@53; the volumetric
    // branch is uniform-false so it is never accessed, but the fixture keeps
    // every declared binding fed with a real (1-texel) 3D view.
    Texture3DSpecification tinySpec;
    tinySpec.Width = 1;
    tinySpec.Height = 1;
    tinySpec.Depth = 1;
    tinySpec.Format = Texture3DFormat::RGBA16F;
    auto tinyVolume = Texture3D::Create(tinySpec);
    ASSERT_NE(tinyVolume, nullptr);
    bool tinyVolumeSeeded = false;

    // Depth 128 / 255 under this projection (near 0.1, far 100) is 0.2 m.
    auto nearSurfaceDepth = MakeSolidTexture(kSize, 128, 128, 128, 255);
    ASSERT_NE(nearSurfaceDepth, nullptr);
    struct RestoreWaterSurfaceDepth
    {
        RHI::ResourceHandle Saved = Renderer3D::GetWaterSurfaceDepthTextureID();
        ~RestoreWaterSurfaceDepth()
        {
            Renderer3D::SetWaterSurfaceDepthTextureID(Saved);
        }
    } restoreWaterSurfaceDepth;

    const auto runChain = [&](f32 density, RHI::ResourceHandle waterSurfaceDepth = RHI::NullResource) -> TArray64<u8>
    {
        TArray64<u8> rendered;
        Renderer3D::SetWaterSurfaceDepthTextureID(waterSurfaceDepth);

        FogUBOData fogData{};
        fogData.ColorAndDensity = glm::vec4(1.0f, 0.0f, 0.0f, density); // red fog
        fogData.DistanceParams = glm::vec4(0.0f, 100.0f, 0.0f, 0.0f);   // heightFalloff 0
        fogData.ScatterParams = glm::vec4(0.0f);
        fogData.RayleighColorAndMaxOpacity = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
        fogData.SunDirection = glm::vec4(0.0f, -1.0f, 0.0f, 0.0f);
        fogData.Flags = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f); // enabled, EXPONENTIAL, no scatter, no volumetric
        fogData.NoiseParams = glm::vec4(0.0f);
        fogData.VolumetricParams = glm::vec4(0.0f);
        fogUbo->SetData(&fogData, sizeof(fogData));

        auto fog = Ref<FogRenderPass>::Create();
        FramebufferSpecification initSpec;
        initSpec.Width = kSize;
        initSpec.Height = kSize;
        initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
        fog->Init(initSpec);
        fog->SetEnabled(true);
        fog->SetPostProcessUBO(postProcessUbo);
        fog->SetCameraUBO(cameraUbo);
        fog->SetVolumetricFogPass(froxel);

        RenderGraph graph;
        graph.SetTransientMaterializationEnabled(true);
        auto& blackboard = graph.GetBlackboard();

        RGResourceDesc fbDesc;
        fbDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        fbDesc.Format = RGResourceFormat::RGBA8UNorm;
        fbDesc.Width = kSize;
        fbDesc.Height = kSize;
        blackboard.Post.PostProcessColor =
            graph.DeclareTransientFramebuffer(ResourceNames::PostProcessColor, fbDesc);

        RGResourceDesc importDesc;
        importDesc.Kind = RGResourceHandle::Kind::Texture2D;
        importDesc.Format = RGResourceFormat::RGBA8UNorm;
        importDesc.Width = kSize;
        importDesc.Height = kSize;
        blackboard.Scene.SceneDepth =
            graph.ImportTextureHandle(ResourceNames::SceneDepth, depthTexture->GetRHIHandle(), importDesc);

        RGResourceDesc halfDesc;
        halfDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        halfDesc.Format = RGResourceFormat::RGBA16Float;
        halfDesc.Width = kHalf;
        halfDesc.Height = kHalf;
        halfDesc.DebugName = std::string(ResourceNames::FogHalfRes);
        blackboard.Scratch.FogHalfRes = graph.DeclareTransientFramebuffer(ResourceNames::FogHalfRes, halfDesc);

        FramebufferSpecification outputSpec;
        outputSpec.Width = kSize;
        outputSpec.Height = kSize;
        outputSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
        Ref<Framebuffer> outputFramebuffer = Framebuffer::Create(outputSpec);
        if (!outputFramebuffer)
        {
            ADD_FAILURE() << "fog output framebuffer creation failed";
            return rendered;
        }
        blackboard.Post.FogColor =
            graph.DeclareTransientFramebuffer(ResourceNames::FogColor, fbDesc, outputFramebuffer);

        auto producer = Ref<PatternProducerPass>::Create(grayInput, blitShader);
        graph.AddNode(producer);
        graph.AddNode(fog);
        graph.SetFinalPass("FogPass");
        graph.BuildFrameGraph();

        auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
        SubmitFrame(
            [&]()
            {
                if (!tinyVolumeSeeded)
                {
                    // One-time: give the never-sampled sampler3D@53 a real 3D
                    // view in its descriptor-baked layout.
                    RenderCommand::ClearTextureFloat(tinyVolume->GetRHIHandle(), 0u, glm::vec4(0.0f));
                    RHI::Barrier seeded{};
                    seeded.Resource = tinyVolume->GetRHIHandle();
                    seeded.Before = RHI::Access::TransferWrite;
                    seeded.After = RHI::Access::ShaderSampleRead;
                    api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &seeded, 1 });
                    tinyVolumeSeeded = true;
                }
                RenderCommand::BindTexture(ShaderBindingLayout::TEX_FROXEL_FOG, tinyVolume->GetRHIHandle());

                graph.Execute();

                RHI::Barrier toSampled{};
                toSampled.Resource = outputFramebuffer->GetColorAttachmentHandle(0);
                toSampled.Before = RHI::Access::ColorAttachmentWrite;
                toSampled.After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
            });

        EXPECT_TRUE(producer->DidDraw);
        EXPECT_TRUE(fog->GetTarget()) << "fog Execute early-returned (input/output/halfres/depth guard)";
        EXPECT_FALSE(froxel->RanThisFrame()) << "the un-graphed froxel chain must not have dispatched";
        for (const auto& failure : graph.GetResolveFailures())
        {
            ADD_FAILURE() << "fog resolve failure: pass='" << failure.PassName.ToView() << "' reason='" << failure.Reason.ToView()
                          << "' x" << failure.Count;
        }
        EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 3u) << "producer + half-res fog + upsample composite";
        EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);

        auto* vkOutput = static_cast<VulkanFramebuffer*>(outputFramebuffer.Raw());
        if (!vkOutput->GetColorAttachmentImage(0)->GetData(rendered, 0))
            ADD_FAILURE() << "fog output readback failed";
        return rendered;
    };

    // Density 0.05 over ~100 view units: factor 0.993 — red fog everywhere.
    const auto fogged = runChain(0.05f);
    ASSERT_EQ(fogged.Num(), static_cast<sizet>(kSize) * kSize * 4);
    for (const auto& [x, y] : { std::pair<u32, u32>{ 64, 64 }, { 8, 8 }, { 120, 120 } })
    {
        const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
        EXPECT_GE(static_cast<int>(fogged[i]), 245) << "far-field pixels must carry the red fog colour at ("
                                                    << x << "," << y << ")";
        EXPECT_LE(static_cast<int>(fogged[i + 1]), 8) << "the gray scene must be almost fully extinguished";
    }

    // Density 0: transmittance 1, inscatter 0 — exact passthrough.
    const auto clear = runChain(0.0f);
    ASSERT_EQ(clear.Num(), static_cast<sizet>(kSize) * kSize * 4);
    u32 maxDiff = 0;
    for (sizet i = 0; i < clear.Num(); i += 4)
    {
        for (sizet c = 0; c < 3; ++c)
        {
            maxDiff = std::max(maxDiff, static_cast<u32>(std::abs(static_cast<int>(clear[i + c]) - 128)));
        }
    }
    EXPECT_LE(maxDiff, 2u) << "zero density must pass the scene through the two-draw chain untouched";

    // A water surface 0.2 m away in front of the far field: the fog is the
    // surface's, 1 % of the red, not the far field's 99 %.
    const auto overWater = runChain(0.05f, nearSurfaceDepth->GetRHIHandle());
    ASSERT_EQ(overWater.Num(), static_cast<sizet>(kSize) * kSize * 4);
    for (const auto& [x, y] : { std::pair<u32, u32>{ 64, 64 }, { 8, 8 }, { 120, 120 } })
    {
        const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
        EXPECT_NEAR(static_cast<int>(overWater[i]), 129, 4)
            << "the fog over a captured water surface must be the surface's, at (" << x << "," << y << ")";
        EXPECT_NEAR(static_cast<int>(overWater[i + 1]), 127, 4)
            << "the scene behind a near water surface must come through, at (" << x << "," << y << ")";
    }

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), 0u);
}

// =============================================================================
// TAA: the history pass — two frames through the RunSinglePassChain harness.
// Frame 1 declares builder.ExtractHistoryTexture(TAAHistory, output, 1): the
// graph's FlushExtractions copies the frame's resolve (the output's second
// attachment, as the pipeline declares it) into the fixture-owned
// history texture (RegisterHistoryTextureSink — CopyImageSubData on this
// backend) and flips the sink's valid flag; frame 1's own history bind falls
// back to the current input (the pass's documented history=current path).
// Frame 2 imports the extracted history (ImportHistoryHandle) — the copy
// left it in a TRANSFER layout, so the sample rides the backend's GL-parity
// bind-time transition seam — and the blend consumes REAL prior content.
//
// Contract on a CHECKERBOARD (not a hard-edge pattern: the variance clamp
// legitimately clips a pixel's own history at a strong edge, so "identical
// frames == identity" only holds where the neighborhood box contains the
// value — a checkerboard's 3x3 box always spans both values):
//   frame 1 (zero velocity, history == current): output == input exactly.
//   frame 2 over the INVERTED checkerboard: every pixel must land at
//   mix(current, history, feedback) = 0.1*current + 0.9*history — far from
//   the no-history result (current), so a dead import, a skipped extract, or
//   a mis-reprojection all fail by ~52 bytes.
// =============================================================================
TEST_F(VulkanPassSuite, TaaResolvesIdentityAndBlendsTheImportedHistory)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    constexpr u8 kLow = 96;
    constexpr u8 kHigh = 160;
    const auto makeChecker = [&](u32 flip) -> Ref<Texture2D>
    {
        TArray64<u8> pixels(static_cast<sizet>(kSize) * kSize * 4);
        for (u32 y = 0; y < kSize; ++y)
        {
            for (u32 x = 0; x < kSize; ++x)
            {
                const u8 v = (((x + y) & 1u) == flip) ? kHigh : kLow;
                const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
                pixels[i + 0] = v;
                pixels[i + 1] = v;
                pixels[i + 2] = v;
                pixels[i + 3] = 255;
            }
        }
        TextureSpecification spec;
        spec.Width = kSize;
        spec.Height = kSize;
        spec.Format = ImageFormat::RGBA8;
        spec.GenerateMips = false;
        auto texture = Texture2D::Create(spec);
        if (texture)
            texture->SetData(pixels.GetData(), static_cast<u32>(pixels.Num()));
        return texture;
    };
    auto checkerA = makeChecker(1u); // odd parity high
    ASSERT_NE(checkerA, nullptr);
    auto checkerB = makeChecker(0u); // even parity high — A inverted
    ASSERT_NE(checkerB, nullptr);

    auto depthTexture = MakeSolidTexture(kSize, 0, 0, 0, 255);
    ASSERT_NE(depthTexture, nullptr);
    auto velocityTexture = MakeSolidTexture(kSize, 0, 0, 0, 255); // zero motion
    ASSERT_NE(velocityTexture, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));
    MotionBlurUBOData motionData{}; // identity — unused on the velocity path
    auto motionUbo = UniformBuffer::Create(sizeof(MotionBlurUBOData), 8);
    motionUbo->SetData(&motionData, sizeof(motionData));

    // Fixture-owned history storage + validity, the RenderPipeline shape.
    auto historyTexture = MakeSolidTexture(kSize, 0, 0, 0, 255);
    ASSERT_NE(historyTexture, nullptr);
    bool historyValid = false;

    m_ExtraSetup = [&](RenderGraph& graph, FrameBlackboard& blackboard)
    {
        RGResourceDesc auxDesc;
        auxDesc.Kind = RGResourceHandle::Kind::Texture2D;
        auxDesc.Format = RGResourceFormat::RGBA8UNorm;
        auxDesc.Width = kSize;
        auxDesc.Height = kSize;
        blackboard.Scene.SceneDepth =
            graph.ImportTextureHandle(ResourceNames::SceneDepth, depthTexture->GetRHIHandle(), auxDesc);
        // TAA reads SceneVelocity, every surface's motion (#1552).
        blackboard.Scene.SceneVelocity =
            graph.ImportTextureHandle(ResourceNames::Velocity, velocityTexture->GetRHIHandle(), auxDesc);
        graph.RegisterHistoryTextureSink(ResourceNames::TAAHistory, historyTexture->GetRHIHandle(), kSize, kSize,
                                         &historyValid);
        if (historyValid)
        {
            blackboard.Temporal.TAAHistory =
                graph.ImportHistoryHandle(ResourceNames::TAAHistory, historyTexture->GetRHIHandle());
        }
    };
    const auto runFrame = [&](const Ref<Texture2D>& input) -> TArray64<u8>
    {
        auto taa = Ref<TAARenderPass>::Create();
        FramebufferSpecification initSpec;
        initSpec.Width = kSize;
        initSpec.Height = kSize;
        initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
        taa->Init(initSpec);
        taa->SetEnabled(true);
        PostProcessSettings settings{};
        settings.TAAFeedback = 0.9f;
        settings.TAASharpness = 0.0f; // the exact-arithmetic contract wants no unsharp term
        taa->SetSettings(settings);

        auto producer = Ref<PatternProducerPass>::Create(input, blitShader);
        return RunSinglePassChain(
            kSize, producer, taa, "TAAPass", ResourceNames::TAAColor,
            [](FrameBlackboard& blackboard, RGFramebufferHandle handle)
            { blackboard.Post.TAAColor = handle; }, 2u, 2u);
    };

    const auto valueAt = [&](u32 x, u32 y, u32 flip) -> int
    { return (((x + y) & 1u) == flip) ? kHigh : kLow; };

    // Frame 1: history invalid -> the pass's history=current fallback makes
    // the resolve an exact identity; the extract fills the history sink.
    const auto frame1 = runFrame(checkerA);
    ASSERT_EQ(frame1.Num(), static_cast<sizet>(kSize) * kSize * 4);
    {
        u32 maxDiff = 0;
        for (u32 y = 0; y < kSize; ++y)
        {
            for (u32 x = 0; x < kSize; ++x)
            {
                const int expected = valueAt(x, y, 1u);
                const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
                maxDiff = std::max(maxDiff,
                                   static_cast<u32>(std::abs(static_cast<int>(frame1[i]) - expected)));
            }
        }
        EXPECT_LE(maxDiff, 2u) << "frame 1: zero velocity + history==current must resolve to the input";
    }
    EXPECT_TRUE(historyValid) << "frame 1 must have extracted TAAColor into the history sink";

    // Frame 2 over the INVERTED checkerboard: current and history disagree at
    // every pixel, both inside the neighborhood clamp box, so the output is
    // the pure feedback blend: 0.1*current + 0.9*history.
    const auto frame2 = runFrame(checkerB);
    ASSERT_EQ(frame2.Num(), static_cast<sizet>(kSize) * kSize * 4);
    {
        u32 maxDiff = 0;
        for (u32 y = 0; y < kSize; ++y)
        {
            for (u32 x = 0; x < kSize; ++x)
            {
                const f32 current = static_cast<f32>(valueAt(x, y, 0u));
                const f32 history = static_cast<f32>(valueAt(x, y, 1u));
                const int expected = static_cast<int>(std::lround(0.1f * current + 0.9f * history));
                const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
                maxDiff = std::max(maxDiff,
                                   static_cast<u32>(std::abs(static_cast<int>(frame2[i]) - expected)));
            }
        }
        EXPECT_LE(maxDiff, 3u) << "frame 2 must blend the IMPORTED history at the feedback weight "
                                  "(current alone here means the extract or the import never happened)";
    }
    EXPECT_TRUE(historyValid) << "frame 2 must re-extract for the frame after it";

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), 0u);
    m_ExtraSetup = nullptr;
}

// =============================================================================
// TAA without a history resolves to its input, WHATEVER THE VELOCITY (#1348).
// With no history the pass binds the current frame where the history goes.
// The shader used to reproject that by the frame's velocity and blend, which
// is a no-op only at zero velocity, as in the test above, and a camera cut, a
// projection change or a restarted sequence is exactly a frame with a large
// one. Here: a 1-pixel checkerboard and a uniform 3-pixel velocity, an odd
// shift, so the reprojected "history" is the INVERTED board, inside the
// neighbourhood box. Blended, every pixel lands far from the input; resolved
// as a history-less frame, every pixel is the input.
// =============================================================================
TEST_F(VulkanPassSuite, TaaWithoutHistoryResolvesToItsInputWhateverTheVelocity)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    constexpr u8 kLow = 96;
    constexpr u8 kHigh = 160;
    TArray64<u8> pixels(static_cast<sizet>(kSize) * kSize * 4);
    for (u32 y = 0; y < kSize; ++y)
    {
        for (u32 x = 0; x < kSize; ++x)
        {
            const u8 v = ((x + y) & 1u) ? kHigh : kLow;
            const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
            pixels[i + 0] = v;
            pixels[i + 1] = v;
            pixels[i + 2] = v;
            pixels[i + 3] = 255;
        }
    }
    TextureSpecification spec;
    spec.Width = kSize;
    spec.Height = kSize;
    spec.Format = ImageFormat::RGBA8;
    spec.GenerateMips = false;
    auto checker = Texture2D::Create(spec);
    ASSERT_NE(checker, nullptr);
    checker->SetData(pixels.GetData(), static_cast<u32>(pixels.Num()));

    auto depthTexture = MakeSolidTexture(kSize, 0, 0, 0, 255);
    ASSERT_NE(depthTexture, nullptr);
    // 6/255 of the frame in x is 3.01 pixels at 128: an odd shift.
    auto velocityTexture = MakeSolidTexture(kSize, 6, 0, 0, 255);
    ASSERT_NE(velocityTexture, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));
    MotionBlurUBOData motionData{};
    auto motionUbo = UniformBuffer::Create(sizeof(MotionBlurUBOData), 8);
    motionUbo->SetData(&motionData, sizeof(motionData));

    m_ExtraSetup = [&](RenderGraph& graph, FrameBlackboard& blackboard)
    {
        RGResourceDesc auxDesc;
        auxDesc.Kind = RGResourceHandle::Kind::Texture2D;
        auxDesc.Format = RGResourceFormat::RGBA8UNorm;
        auxDesc.Width = kSize;
        auxDesc.Height = kSize;
        blackboard.Scene.SceneDepth =
            graph.ImportTextureHandle(ResourceNames::SceneDepth, depthTexture->GetRHIHandle(), auxDesc);
        blackboard.Scene.SceneVelocity =
            graph.ImportTextureHandle(ResourceNames::Velocity, velocityTexture->GetRHIHandle(), auxDesc);
        // No TAAHistory import: this is the first frame of a lineage.
    };

    auto taa = Ref<TAARenderPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    taa->Init(initSpec);
    taa->SetEnabled(true);
    PostProcessSettings settings{};
    settings.TAAFeedback = 0.9f;
    settings.TAASharpness = 0.0f;
    taa->SetSettings(settings);
    auto producer = Ref<PatternProducerPass>::Create(checker, blitShader);
    const auto frame = RunSinglePassChain(
        kSize, producer, taa, "TAAPass", ResourceNames::TAAColor,
        [](FrameBlackboard& blackboard, RGFramebufferHandle handle)
        { blackboard.Post.TAAColor = handle; }, 2u, 2u);
    ASSERT_EQ(frame.Num(), static_cast<sizet>(kSize) * kSize * 4);

    // Away from the left/right borders, where a 3-pixel shift leaves the frame.
    u32 maxDiff = 0;
    for (u32 y = 0; y < kSize; ++y)
    {
        for (u32 x = 8; x < kSize - 8; ++x)
        {
            const int expected = ((x + y) & 1u) ? kHigh : kLow;
            const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
            maxDiff = std::max(maxDiff, static_cast<u32>(std::abs(static_cast<int>(frame[i]) - expected)));
        }
    }
    EXPECT_LE(maxDiff, 2u) << "a history-less frame blended the current frame with a copy of itself displaced by "
                              "the velocity";

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), 0u);
    m_ExtraSetup = nullptr;
}

// =============================================================================
// TAA's sharpen stays inside the range it sharpens (#1533). The unsharp mask
// ran unbounded on linear colour, so beside one bright sample a dark pixel's
// 3x3 mean was far above its own value and the mask drove it below zero: the
// black ring a sun glint printed in its bloom. One frame (history == current,
// so the resolve is the input, except at an isolated white pixel, whose own
// history the variance clip pulls toward its dark field), sharpness 1:
//   - TOP HALF, a dark field (13) with isolated white pixels: no pixel may
//     fall below its own 3x3 minimum. Unbounded, a white pixel's neighbours
//     read 13 - 40 and print 0.
//   - BOTTOM HALF, a soft edge 64 | 96 | 160 | 192: the mask must still
//     steepen it (96 down, 160 up), so the bound has not switched it off.
//   - THE HISTORY: the sink the graph fills for next frame holds the resolve
//     (the input, wherever the clip leaves it), not the sharpened frame: at
//     the soft edge the shown frame is steepened, the history is not. Kept in
//     the history, the
//     sharpen's current-frame high-pass piled up frame after frame: a
//     stochastic coat's sample noise, the dog's walk resolved to only half of
//     what its samples shimmer (B6).
// =============================================================================
TEST_F(VulkanPassSuite, TaaSharpenStaysInsideItsRangeAndOutOfTheHistory)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    constexpr u8 kDark = 13;
    const auto valueAt = [](u32 x, u32 y) -> u8
    {
        if (y < kSize / 2u)
        {
            return ((x % 8u) == 4u && (y % 8u) == 4u) ? u8{ 255 } : kDark;
        }
        return x <= 60u ? u8{ 64 } : x == 61u ? u8{ 96 }
                                 : x == 62u   ? u8{ 160 }
                                              : u8{ 192 };
    };
    TArray64<u8> pixels(static_cast<sizet>(kSize) * kSize * 4);
    for (u32 y = 0; y < kSize; ++y)
    {
        for (u32 x = 0; x < kSize; ++x)
        {
            const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
            pixels[i + 0] = pixels[i + 1] = pixels[i + 2] = valueAt(x, y);
            pixels[i + 3] = 255;
        }
    }
    TextureSpecification spec;
    spec.Width = kSize;
    spec.Height = kSize;
    spec.Format = ImageFormat::RGBA8;
    spec.GenerateMips = false;
    auto input = Texture2D::Create(spec);
    ASSERT_NE(input, nullptr);
    input->SetData(pixels.GetData(), static_cast<u32>(pixels.Num()));

    auto depthTexture = MakeSolidTexture(kSize, 0, 0, 0, 255);
    ASSERT_NE(depthTexture, nullptr);
    auto velocityTexture = MakeSolidTexture(kSize, 0, 0, 0, 255); // zero motion
    ASSERT_NE(velocityTexture, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));
    MotionBlurUBOData motionData{};
    auto motionUbo = UniformBuffer::Create(sizeof(MotionBlurUBOData), 8);
    motionUbo->SetData(&motionData, sizeof(motionData));

    auto historyTexture = MakeSolidTexture(kSize, 0, 0, 0, 255);
    ASSERT_NE(historyTexture, nullptr);
    bool historyValid = false;
    m_ExtraSetup = [&](RenderGraph& graph, FrameBlackboard& blackboard)
    {
        RGResourceDesc auxDesc;
        auxDesc.Kind = RGResourceHandle::Kind::Texture2D;
        auxDesc.Format = RGResourceFormat::RGBA8UNorm;
        auxDesc.Width = kSize;
        auxDesc.Height = kSize;
        blackboard.Scene.SceneDepth =
            graph.ImportTextureHandle(ResourceNames::SceneDepth, depthTexture->GetRHIHandle(), auxDesc);
        blackboard.Scene.SceneVelocity =
            graph.ImportTextureHandle(ResourceNames::Velocity, velocityTexture->GetRHIHandle(), auxDesc);
        graph.RegisterHistoryTextureSink(ResourceNames::TAAHistory, historyTexture->GetRHIHandle(), kSize, kSize,
                                         &historyValid);
    };
    // TRANSFER_DST after the history copy; GetData's one-shot readback assumes
    // the SHADER_READ_ONLY steady state.
    m_AfterExecute = [&]()
    {
        auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
        RHI::Barrier toSampled{};
        toSampled.Resource = historyTexture->GetRHIHandle();
        toSampled.Before = RHI::Access::TransferWrite;
        toSampled.After = RHI::Access::ShaderSampleRead;
        api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
    };

    auto taa = Ref<TAARenderPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    taa->Init(initSpec);
    taa->SetEnabled(true);
    PostProcessSettings settings{};
    settings.TAAFeedback = 0.9f;
    settings.TAASharpness = 1.0f;
    taa->SetSettings(settings);
    auto producer = Ref<PatternProducerPass>::Create(input, blitShader);
    const auto frame = RunSinglePassChain(
        kSize, producer, taa, "TAAPass", ResourceNames::TAAColor,
        [](FrameBlackboard& blackboard, RGFramebufferHandle handle)
        { blackboard.Post.TAAColor = handle; }, 2u, 2u);
    m_AfterExecute = nullptr;
    ASSERT_EQ(frame.Num(), static_cast<sizet>(kSize) * kSize * 4);
    const auto out = [&](u32 x, u32 y)
    { return static_cast<int>(frame[(static_cast<sizet>(y) * kSize + x) * 4]); };

    int worstUndershoot = 0;
    u32 below = 0;
    for (u32 y = 4; y < kSize / 2u - 4u; ++y)
    {
        for (u32 x = 4; x < kSize - 4u; ++x)
        {
            int lowest = 255;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                    lowest = std::min(lowest, static_cast<int>(valueAt(x + dx, y + dy)));
            const int undershoot = lowest - out(x, y);
            worstUndershoot = std::max(worstUndershoot, undershoot);
            below += undershoot > 2 ? 1u : 0u;
        }
    }
    EXPECT_EQ(below, 0u) << "the sharpen pushed " << below << " pixels below their 3x3 minimum (worst by "
                         << worstUndershoot << " of 255): an unbounded unsharp mask prints a dark ring round a bright "
                                               "sample";
    const int soft = out(61, 96);
    const int hard = out(62, 96);
    EXPECT_LT(soft, 96 - 5) << "the soft edge's low side was not sharpened: the bound switched the sharpen off";
    EXPECT_GT(hard, 160 + 5) << "the soft edge's high side was not sharpened: the bound switched the sharpen off";
    EXPECT_GE(soft, 64 - 2) << "the soft edge undershot its own range";
    EXPECT_LE(hard, 192 + 2) << "the soft edge overshot its own range";

    // The history holds the resolve: the input everywhere but the isolated white
    // pixels (the variance clip's, see the header), the steepened edge included.
    ASSERT_TRUE(historyValid) << "the pass did not extract its history";
    TArray64<u8> history;
    ASSERT_TRUE(historyTexture->GetData(history, 0)) << "history readback failed";
    ASSERT_EQ(history.Num(), static_cast<sizet>(kSize) * kSize * 4);
    u32 historyDiff = 0;
    for (u32 y = 0; y < kSize; ++y)
    {
        for (u32 x = 0; x < kSize; ++x)
        {
            if (valueAt(x, y) == 255u)
                continue;
            const int kept = static_cast<int>(history[(static_cast<sizet>(y) * kSize + x) * 4]);
            historyDiff = std::max(historyDiff, static_cast<u32>(std::abs(kept - static_cast<int>(valueAt(x, y)))));
        }
    }
    EXPECT_LE(historyDiff, 2u) << "the history differs from the resolve by up to " << historyDiff
                               << " of 255: the sharpened frame went into the history";

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), 0u);
    m_ExtraSetup = nullptr;
}

// =============================================================================
// OITResolve: the in-place read-modify-write pass — it renames SceneColor
// (WriteNewVersion) and composites INTO the framebuffer the producer just
// drew, with per-attachment blend: attachment 0 enabled via
// SetBlendStateForAttachment while the FACTORS come from the global
// SetBlendFunc(OneMinusSrcAlpha, SrcAlpha) — the exact GL glEnablei-vs-
// glBlendFunci split whose Vulkan lowering this tenant fixed (the recorded
// state previously diverted the factors to the never-written per-attachment
// array, i.e. Zero/Zero, whenever the per-attachment ENABLE was set).
//
// Contract over a blue background with an imported half-red accum and a
// split revealage: rows with revealage 0.251 must land at the EXACT
// weighted-blended composite (avg*(1-r) + bg*r), and rows with revealage 1.0
// take the shader's discard path — background untouched, byte-exact.
// =============================================================================
TEST_F(VulkanPassSuite, OitResolveCompositesAccumOverTheSceneByRevealage)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    auto backgroundInput = MakeSolidTexture(kSize, 0, 0, 200, 255);
    ASSERT_NE(backgroundInput, nullptr);
    // Accum: sum(Ci*ai*wi) = (0.502, 0, 0), sum(ai*wi) = 1 -> average (0.502, 0, 0).
    auto accumTexture = MakeSolidTexture(kSize, 128, 0, 0, 255);
    ASSERT_NE(accumTexture, nullptr);
    // Revealage .r: rows < 64 keep 0.251 of the background; rows >= 64 are
    // fully revealed (1.0) and must DISCARD.
    auto revealageTexture = MakeHorizontalSplitTexture(kSize, 64, { 64, 64, 64, 255 }, { 255, 255, 255, 255 });
    ASSERT_NE(revealageTexture, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));

    RenderGraph graph;
    graph.SetTransientMaterializationEnabled(true);
    auto& blackboard = graph.GetBlackboard();

    RGResourceDesc fbDesc;
    fbDesc.Kind = RGResourceHandle::Kind::Framebuffer;
    fbDesc.Format = RGResourceFormat::RGBA8UNorm;
    fbDesc.Width = kSize;
    fbDesc.Height = kSize;
    // The RMW target: caller-backed SceneColor — the producer writes it, the
    // resolve composites into the SAME physical through its renamed version.
    FramebufferSpecification outputSpec;
    outputSpec.Width = kSize;
    outputSpec.Height = kSize;
    outputSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    Ref<Framebuffer> sceneFramebuffer = Framebuffer::Create(outputSpec);
    ASSERT_TRUE(sceneFramebuffer);
    blackboard.Scene.SceneColor =
        graph.DeclareTransientFramebuffer(ResourceNames::SceneColor, fbDesc, sceneFramebuffer);

    RGResourceDesc importDesc;
    importDesc.Kind = RGResourceHandle::Kind::Texture2D;
    importDesc.Format = RGResourceFormat::RGBA8UNorm;
    importDesc.Width = kSize;
    importDesc.Height = kSize;
    blackboard.OIT.OITAccum =
        graph.ImportTextureHandle(ResourceNames::OITAccum, accumTexture->GetRHIHandle(), importDesc);
    blackboard.OIT.OITRevealage =
        graph.ImportTextureHandle(ResourceNames::OITRevealage, revealageTexture->GetRHIHandle(), importDesc);

    auto resolve = Ref<OITResolveRenderPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    resolve->Init(initSpec);
    resolve->SetEnabled(true);
    resolve->SetHasContributors(true); // the frame-gate a contributor pass normally sets

    auto producer = Ref<PatternProducerPass>::Create(
        backgroundInput, blitShader, std::string(ResourceNames::SceneColor),
        std::string(ResourceNames::SceneColorTexture),
        [](FrameBlackboard& board) -> RGFramebufferHandle&
        { return board.Scene.SceneColor; });
    graph.AddNode(producer);
    graph.AddNode(resolve);
    graph.SetFinalPass("OITResolvePass");
    graph.BuildFrameGraph();

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    SubmitFrame(
        [&]()
        {
            graph.Execute();

            RHI::Barrier toSampled{};
            toSampled.Resource = sceneFramebuffer->GetColorAttachmentHandle(0);
            toSampled.Before = RHI::Access::ColorAttachmentWrite;
            toSampled.After = RHI::Access::ShaderSampleRead;
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
        });

    EXPECT_TRUE(producer->DidDraw);
    for (const auto& failure : graph.GetResolveFailures())
    {
        ADD_FAILURE() << "OIT resolve failure: pass='" << failure.PassName.ToView() << "' reason='" << failure.Reason.ToView()
                      << "' x" << failure.Count;
    }
    // (OITResolveRenderPass never publishes m_Target — GetTarget() is not a
    // seam here; the composite READBACK is the execute proof.)
    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 2u) << "producer + one resolve draw";
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);

    TArray64<u8> rendered;
    auto* vkOutput = static_cast<VulkanFramebuffer*>(sceneFramebuffer.Raw());
    ASSERT_TRUE(vkOutput->GetColorAttachmentImage(0)->GetData(rendered, 0));
    ASSERT_EQ(rendered.Num(), static_cast<sizet>(kSize) * kSize * 4);

    const auto px = [&](u32 x, u32 y)
    {
        const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
        return std::array<int, 3>{ rendered[i], rendered[i + 1], rendered[i + 2] };
    };
    // Blended band: dst' = avg*(1 - r) + dst*r with avg = (0.502, 0, 0),
    // r = 64/255 = 0.251, dst = (0, 0, 0.784):
    //   R = 0.502 * 0.749          = 0.376 -> 96
    //   B = 0.784 * 0.251          = 0.197 -> 50
    const auto blended = px(64, 32);
    EXPECT_NEAR(blended[0], 96, 3) << "the accum's average colour must blend in by (1 - revealage)";
    EXPECT_LE(blended[1], 3);
    EXPECT_NEAR(blended[2], 50, 3) << "the background must survive by exactly revealage";
    // Discard band: revealage 1.0 -> the shader discards, background exact.
    const auto discarded = px(64, 96);
    EXPECT_EQ(discarded[0], 0) << "full revealage must take the discard path (background untouched)";
    EXPECT_EQ(discarded[1], 0);
    EXPECT_NEAR(discarded[2], 200, 1);

    EXPECT_EQ(api.GetUnimplementedStubHitCount(), 0u);
}

// =============================================================================
// DepthVelocityUpscale: the suite's first MRT tenant — one draw with
// SetDrawBuffers({0, 1}) into a two-attachment backed framebuffer, RT0 the
// nearest-upscaled depth, RT1 the nearest-upscaled velocity. No producer:
// both inputs are imported reduced-resolution textures.
//
// The caller backing mirrors production's {R32Float, RG16Float} exactly. It
// used to stand RT0 up as RG32F because FramebufferTextureFormat had no
// single-channel float colour member and ToFramebufferFormat answered None for
// RGResourceFormat::R32Float — which silently dropped production's RT0 on the
// POOLED path (issue #772, fixed: the enum now carries R32F and both backends
// translate it). RT0 is a true R32F here so the tenant rides the same
// attachment format production does.
//
// Contract: a 64x64 two-band depth/velocity pair lands in the 128x128 output
// with EXACT per-texel values and a hard band edge at the doubled row — the
// nearest tap's defining property (a bilinear upsample would invent
// intermediate depths across the seam, the exact artefact #480 exists to
// prevent).
// =============================================================================
TEST_F(VulkanPassSuite, DepthVelocityUpscaleNearestUpsamplesExactValues)
{
    constexpr u32 kSize = 128;
    constexpr u32 kReduced = kSize / 2;
    VulkanFrameArena::Get().BeginFrame(0);

    // Reduced-res stand-ins, split at reduced row 32 (output row 64).
    auto depthTexture = MakeHorizontalSplitTexture(kReduced, 32, { 200, 200, 200, 255 }, { 50, 50, 50, 255 });
    ASSERT_NE(depthTexture, nullptr);
    auto velocityTexture = MakeHorizontalSplitTexture(kReduced, 32, { 10, 240, 0, 255 }, { 80, 30, 0, 255 });
    ASSERT_NE(velocityTexture, nullptr);

    RenderGraph graph;
    graph.SetTransientMaterializationEnabled(true);
    auto& blackboard = graph.GetBlackboard();

    RGResourceDesc importDesc;
    importDesc.Kind = RGResourceHandle::Kind::Texture2D;
    importDesc.Format = RGResourceFormat::RGBA8UNorm;
    importDesc.Width = kReduced;
    importDesc.Height = kReduced;
    blackboard.Scene.SceneDepth =
        graph.ImportTextureHandle(ResourceNames::SceneDepth, depthTexture->GetRHIHandle(), importDesc);
    // The upscale reads SceneVelocity, every surface's motion (#1552).
    blackboard.Scene.SceneVelocity =
        graph.ImportTextureHandle(ResourceNames::Velocity, velocityTexture->GetRHIHandle(), importDesc);

    FramebufferSpecification outputSpec;
    outputSpec.Width = kSize;
    outputSpec.Height = kSize;
    // The production pair, verbatim: R32F depth + RG16F velocity (#772).
    outputSpec.Attachments = { FramebufferTextureFormat::R32F, FramebufferTextureFormat::RG16F };
    Ref<Framebuffer> outputFramebuffer = Framebuffer::Create(outputSpec);
    ASSERT_TRUE(outputFramebuffer);

    RGResourceDesc dvDesc;
    dvDesc.Kind = RGResourceHandle::Kind::Framebuffer;
    dvDesc.Width = kSize;
    dvDesc.Height = kSize;
    dvDesc.Attachments = { RGResourceFormat::R32Float, RGResourceFormat::RG16Float }; // production mirror
    dvDesc.DebugName = std::string(ResourceNames::UpscaledDepthVelocity);
    blackboard.Post.UpscaledDepthVelocity =
        graph.DeclareTransientFramebuffer(ResourceNames::UpscaledDepthVelocity, dvDesc, outputFramebuffer);

    auto upscale = Ref<DepthVelocityUpscalePass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    upscale->Init(initSpec);
    upscale->SetEnabled(true);
    upscale->SetRenderScale(0.5f);

    graph.AddNode(upscale);
    graph.SetFinalPass("DepthVelocityUpscalePass");
    graph.BuildFrameGraph();

    // Setup must have published the full-res views for the post band.
    EXPECT_TRUE(blackboard.Post.UpscaledSceneDepthTexture.IsValid());
    EXPECT_TRUE(blackboard.Post.UpscaledVelocityTexture.IsValid());

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    SubmitFrame(
        [&]()
        {
            graph.Execute();

            for (u32 attachment = 0; attachment < 2u; ++attachment)
            {
                RHI::Barrier toSampled{};
                toSampled.Resource = outputFramebuffer->GetColorAttachmentHandle(attachment);
                toSampled.Before = RHI::Access::ColorAttachmentWrite;
                toSampled.After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
            }
        });

    EXPECT_TRUE(upscale->GetTarget()) << "DepthVelocityUpscale early-returned (input/output guard)";
    for (const auto& failure : graph.GetResolveFailures())
    {
        ADD_FAILURE() << "upscale resolve failure: pass='" << failure.PassName.ToView() << "' reason='" << failure.Reason.ToView()
                      << "' x" << failure.Count;
    }
    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 1u) << "one MRT2 fullscreen draw, no producer";
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);

    auto* vkOutput = static_cast<VulkanFramebuffer*>(outputFramebuffer.Raw());
    TArray64<u8> depthBytes;
    ASSERT_TRUE(vkOutput->GetColorAttachmentImage(0)->GetData(depthBytes, 0));
    ASSERT_EQ(depthBytes.Num(), static_cast<sizet>(kSize) * kSize * 4); // R32F
    TArray64<u8> velocityBytes;
    ASSERT_TRUE(vkOutput->GetColorAttachmentImage(1)->GetData(velocityBytes, 0));
    ASSERT_EQ(velocityBytes.Num(), static_cast<sizet>(kSize) * kSize * 4); // RG16F

    const auto depthAt = [&](u32 x, u32 y) -> f32
    {
        const auto* floats = reinterpret_cast<const f32*>(depthBytes.GetData());
        return floats[static_cast<sizet>(y) * kSize + x];
    };
    const auto velocityAt = [&](u32 x, u32 y) -> glm::vec2
    {
        const auto* halves = reinterpret_cast<const u16*>(velocityBytes.GetData());
        const sizet i = (static_cast<sizet>(y) * kSize + x) * 2;
        return { HalfToFloat(halves[i]), HalfToFloat(halves[i + 1]) };
    };

    constexpr f32 kNear = 200.0f / 255.0f;
    constexpr f32 kFar = 50.0f / 255.0f;
    // Exact values inside each band (UNORM8 decode and the nearest tap are
    // both exactly-rounded; RT0 is f32 end to end).
    EXPECT_NEAR(depthAt(20, 20), kNear, 1e-6f);
    EXPECT_NEAR(depthAt(100, 100), kFar, 1e-6f);
    // The band edge doubles EXACTLY: output row 63 still reads reduced row 31,
    // row 64 reads reduced row 32 — no invented intermediate value.
    EXPECT_NEAR(depthAt(64, 63), kNear, 1e-6f) << "the nearest tap must not blend across the seam";
    EXPECT_NEAR(depthAt(64, 64), kFar, 1e-6f) << "the nearest tap must not blend across the seam";
    // Velocity rides RT1 through the same tap (f16 storage tolerance).
    const glm::vec2 topVelocity = velocityAt(20, 20);
    EXPECT_NEAR(topVelocity.x, 10.0f / 255.0f, 2e-3f);
    EXPECT_NEAR(topVelocity.y, 240.0f / 255.0f, 2e-3f);
    const glm::vec2 bottomVelocity = velocityAt(100, 100);
    EXPECT_NEAR(bottomVelocity.x, 80.0f / 255.0f, 2e-3f);
    EXPECT_NEAR(bottomVelocity.y, 30.0f / 255.0f, 2e-3f);

    EXPECT_EQ(api.GetUnimplementedStubHitCount(), 0u);
}

// =============================================================================
// SSR: the pass-owned min-HZB is (re)built by COMPUTE inside Execute
// (HZBGenerator::Generate — dispatches + its own barriers, the Wave B
// HZBParams@59 per-dispatch route), then one fullscreen draw consumes five
// samplers (scene colour, depth, G-Buffer normal + albedo, the HZB) under
// SSRParams@38.
//
// Contract — the documented FLOOR: Intensity 0 makes the final blend factor
// exactly 0, so the output must equal the input byte-for-byte WHILE the full
// machinery still runs (non-sky depth + low roughness keep every early-out
// closed: the HiZ march, the binary search and the HZB compute chain all
// execute — zero stubs / zero validation errors is the proof). The
// mirror-plane contract (a known emitter reflected onto a known receiver)
// needs oct-encoded tilted normals and a two-wall depth field whose reflected
// rays land on-screen — deferred to the wave's hardening slice; this floor
// pins the machinery and the intensity lever's OFF side.
// =============================================================================
TEST_F(VulkanPassSuite, SsrPassesThroughAtZeroIntensityWithTheHzbChainLive)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    const std::vector<f32> pattern = MakeHardEdgePattern(kSize);
    TArray64<u8> patternRgba8(static_cast<sizet>(kSize) * kSize * 4);
    for (sizet i = 0; i < patternRgba8.Num(); ++i)
        patternRgba8[i] = static_cast<u8>(std::lround(std::clamp(pattern[i], 0.0f, 1.0f) * 255.0f));
    TextureSpecification patternSpec;
    patternSpec.Width = kSize;
    patternSpec.Height = kSize;
    patternSpec.Format = ImageFormat::RGBA8;
    patternSpec.GenerateMips = false;
    auto patternTexture = Texture2D::Create(patternSpec);
    ASSERT_NE(patternTexture, nullptr);
    patternTexture->SetData(patternRgba8.GetData(), static_cast<u32>(patternRgba8.Num()));

    auto depthTexture = MakeSolidTexture(kSize, 128, 128, 128, 255); // mid depth — NOT sky
    ASSERT_NE(depthTexture, nullptr);
    auto normalTexture = MakeSolidTexture(kSize, 0, 0, 0, 255); // oct(0,0) -> +Z, roughness 0
    ASSERT_NE(normalTexture, nullptr);
    auto albedoTexture = MakeSolidTexture(kSize, 200, 200, 200, 0); // metallic 0
    ASSERT_NE(albedoTexture, nullptr);
    // The indirect specular term SSR replaces and its weight (issue #1325).
    // Zero: at intensity 0 the delta is zero whatever they hold.
    auto specularTexture = MakeSolidTexture(kSize, 0, 0, 0, 0);
    ASSERT_NE(specularTexture, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));

    m_ExtraSetup = [&](RenderGraph& graph, FrameBlackboard& blackboard)
    {
        RGResourceDesc auxDesc;
        auxDesc.Kind = RGResourceHandle::Kind::Texture2D;
        auxDesc.Format = RGResourceFormat::RGBA8UNorm;
        auxDesc.Width = kSize;
        auxDesc.Height = kSize;
        blackboard.Scene.SceneDepth =
            graph.ImportTextureHandle(ResourceNames::SceneDepth, depthTexture->GetRHIHandle(), auxDesc);
        blackboard.GBuffer.GBufferNormal =
            graph.ImportTextureHandle(ResourceNames::GBufferNormal, normalTexture->GetRHIHandle(), auxDesc);
        blackboard.GBuffer.GBufferAlbedo =
            graph.ImportTextureHandle(ResourceNames::GBufferAlbedo, albedoTexture->GetRHIHandle(), auxDesc);
        blackboard.Post.IndirectSpecularTexture = graph.ImportTextureHandle(
            ResourceNames::IndirectSpecularTexture, specularTexture->GetRHIHandle(), auxDesc);
        blackboard.Post.IndirectSpecularWeightTexture = graph.ImportTextureHandle(
            ResourceNames::IndirectSpecularWeightTexture, specularTexture->GetRHIHandle(), auxDesc);

        // The stochastic-signal scratch pair the pass has needed since #902 —
        // see the SSGI case above for why this is contract rather than
        // scaffolding. With no history imported the resolve passes the current
        // signal straight through, so the intensity-0 passthrough floor this
        // test pins is unchanged: a zero delta composites to the input exactly.
        RGResourceDesc signalDesc;
        signalDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        signalDesc.Format = RGResourceFormat::RGBA16Float;
        signalDesc.Width = kSize;
        signalDesc.Height = kSize;
        signalDesc.DebugName = std::string(ResourceNames::SSRSignal);
        // Attachment 1 is the guide plane (#708) whose ROUGHNESS sets both
        // spatial stages' radius — at intensity 0 they filter a zero delta, so
        // the passthrough floor below is unchanged either way.
        signalDesc.Attachments = {
            RGResourceFormat::RGBA16Float,
            RGResourceFormat::RGBA16Float,
        };
        blackboard.Scratch.SSRSignal =
            graph.DeclareTransientFramebuffer(ResourceNames::SSRSignal, signalDesc);
        signalDesc.Attachments.Reset();
        signalDesc.DebugName = std::string(ResourceNames::SSRPreBlurred);
        blackboard.Scratch.SSRPreBlurred =
            graph.DeclareTransientFramebuffer(ResourceNames::SSRPreBlurred, signalDesc);
        signalDesc.DebugName = std::string(ResourceNames::SSRResolved);
        blackboard.Scratch.SSRResolved =
            graph.DeclareTransientFramebuffer(ResourceNames::SSRResolved, signalDesc);
        signalDesc.DebugName = std::string(ResourceNames::SSRDenoised);
        blackboard.Scratch.SSRDenoised =
            graph.DeclareTransientFramebuffer(ResourceNames::SSRDenoised, signalDesc);
    };

    auto ssr = Ref<SSRRenderPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    ssr->Init(initSpec); // compiles PostProcess_SSR + brings up the min-HZB generator
    ssr->SetEnabled(true);

    SSRUBOData ssrData{};
    ssrData.Projection = glm::perspectiveRH_NO(glm::radians(90.0f), 1.0f, 0.1f, 100.0f);
    ssrData.InverseProjection = glm::inverse(ssrData.Projection);
    ssrData.View = glm::mat4(1.0f);
    ssrData.RayParams = glm::vec4(32.0f, 10.0f, 0.5f, 0.25f);
    ssrData.ShadeParams = glm::vec4(0.0f, 0.6f, 0.1f, 4.0f); // Intensity 0 — the passthrough lever
    ssrData.ScreenParams = glm::vec4(static_cast<f32>(kSize), static_cast<f32>(kSize),
                                     1.0f / static_cast<f32>(kSize), 1.0f / static_cast<f32>(kSize));
    ssrData.Flags = glm::vec4(0.0f);
    const glm::vec2 hzbUVFactor = ssr->GetHZBUVFactor();
    ssrData.HZBParams = glm::vec4(hzbUVFactor.x, hzbUVFactor.y, static_cast<f32>(ssr->GetHZBMipCount()), 1.0f);
    auto ssrUbo = UniformBuffer::Create(sizeof(SSRUBOData), 38);
    ssrUbo->SetData(&ssrData, sizeof(ssrData));
    ssr->SetSSRUBO(ssrUbo);

    auto producer = Ref<PatternProducerPass>::Create(
        patternTexture, blitShader, std::string(ResourceNames::SceneColor),
        std::string(ResourceNames::SceneColorTexture),
        [](FrameBlackboard& blackboard) -> RGFramebufferHandle&
        { return blackboard.Scene.SceneColor; });
    // 6 = the producer's draw plus SSR's five (signal, pre-blur, resolve,
    // post-blur, composite) — issue #708 added the two spatial stages, and both
    // run because the default radii are non-zero.
    const auto rendered = RunSinglePassChain(kSize, producer, ssr, "SSRPass", ResourceNames::SSRColor, [](FrameBlackboard& blackboard, RGFramebufferHandle handle)
                                             { blackboard.Post.SSRColor = handle; }, 6u);
    ASSERT_EQ(rendered.Num(), patternRgba8.Num());

    u32 maxDiff = 0;
    for (sizet i = 0; i < rendered.Num(); i += 4)
    {
        for (sizet c = 0; c < 3; ++c)
        {
            maxDiff = std::max(maxDiff, static_cast<u32>(std::abs(static_cast<int>(rendered[i + c]) -
                                                                  static_cast<int>(patternRgba8[i + c]))));
        }
    }
    EXPECT_LE(maxDiff, 2u) << "Intensity 0 must pass the scene through while the march + HZB chain run";

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), 0u)
        << "the in-Execute HZB compute chain (Resize/Generate dispatches) must not fall through to a stub";
    m_ExtraSetup = nullptr;
}

TEST_F(VulkanPassSuite, SsrResolvePreservesSignedRareHistoryAndRejectsMotion)
{
    // VulkanPassSuite::SetUp gates the device before bring-up. A second probe
    // here would reset Volk's pointers underneath that already-live device.
    constexpr u32 kSize = 64;
    VulkanFrameArena::Get().BeginFrame(0);

    // A zero current delta and flat neighbours cannot justify clipping a rare
    // signed history draw. Drive the actual five-stage SSR Execute, including
    // its UBO patch and composite, against an analytic linear-blend reference.
    constexpr u8 kBase = 128;
    constexpr f32 kFeedback = 0.92f;
    const glm::vec3 historySignal{ 0.25f, -0.125f, 0.0625f };
    auto patternTexture = MakeSolidTexture(kSize, kBase, kBase, kBase, 255);
    ASSERT_NE(patternTexture, nullptr);
    auto makeFloatTexture = [&](const glm::vec4& value)
    {
        TextureSpecification spec;
        spec.Width = kSize;
        spec.Height = kSize;
        spec.Format = ImageFormat::RGBA32F;
        spec.GenerateMips = false;
        auto texture = Texture2D::Create(spec);
        TArray64<glm::vec4> pixels(static_cast<sizet>(kSize) * kSize);
        std::fill(pixels.begin(), pixels.end(), value);
        if (texture)
            texture->SetData(pixels.GetData(), static_cast<u32>(pixels.Num() * sizeof(glm::vec4)));
        return texture;
    };
    Ref<Texture2D> historyTexture;
    Ref<Texture2D> velocityTexture;
    auto depthTexture = MakeSolidTexture(kSize, 128, 128, 128, 255); // mid depth — NOT sky
    ASSERT_NE(depthTexture, nullptr);
    auto normalTexture = MakeSolidTexture(kSize, 0, 0, 0, 255); // oct(0,0) -> +Z, roughness 0
    ASSERT_NE(normalTexture, nullptr);
    auto albedoTexture = MakeSolidTexture(kSize, 200, 200, 200, 0); // metallic 0
    ASSERT_NE(albedoTexture, nullptr);
    // The indirect specular term SSR replaces and its weight (issue #1325).
    // Zero: at intensity 0 the delta is zero whatever they hold.
    auto specularTexture = MakeSolidTexture(kSize, 0, 0, 0, 0);
    ASSERT_NE(specularTexture, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));

    m_ExtraSetup = [&](RenderGraph& graph, FrameBlackboard& blackboard)
    {
        RGResourceDesc auxDesc;
        auxDesc.Kind = RGResourceHandle::Kind::Texture2D;
        auxDesc.Format = RGResourceFormat::RGBA8UNorm;
        auxDesc.Width = kSize;
        auxDesc.Height = kSize;
        blackboard.Scene.SceneDepth =
            graph.ImportTextureHandle(ResourceNames::SceneDepth, depthTexture->GetRHIHandle(), auxDesc);
        blackboard.GBuffer.GBufferNormal =
            graph.ImportTextureHandle(ResourceNames::GBufferNormal, normalTexture->GetRHIHandle(), auxDesc);
        blackboard.GBuffer.GBufferAlbedo =
            graph.ImportTextureHandle(ResourceNames::GBufferAlbedo, albedoTexture->GetRHIHandle(), auxDesc);
        blackboard.Post.IndirectSpecularTexture = graph.ImportTextureHandle(
            ResourceNames::IndirectSpecularTexture, specularTexture->GetRHIHandle(), auxDesc);
        blackboard.Post.IndirectSpecularWeightTexture = graph.ImportTextureHandle(
            ResourceNames::IndirectSpecularWeightTexture, specularTexture->GetRHIHandle(), auxDesc);

        auxDesc.Format = RGResourceFormat::RGBA32Float;
        blackboard.GBuffer.Velocity = graph.ImportTextureHandle(
            ResourceNames::Velocity, velocityTexture->GetRHIHandle(), auxDesc);
        blackboard.Temporal.SSRHistory = graph.ImportHistoryHandle(
            ResourceNames::SSRHistory, historyTexture->GetRHIHandle(), auxDesc);

        // Match the production scratch bands. The trace writes zero current
        // delta; the imported history carries the signed rare-sample energy.
        RGResourceDesc signalDesc;
        signalDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        signalDesc.Format = RGResourceFormat::RGBA16Float;
        signalDesc.Width = kSize;
        signalDesc.Height = kSize;
        signalDesc.DebugName = std::string(ResourceNames::SSRSignal);
        // Attachment 1 is the roughness guide. The uniform signal preserves
        // the analytic accumulated result through the spatial filtering stages.
        signalDesc.Attachments = {
            RGResourceFormat::RGBA16Float,
            RGResourceFormat::RGBA16Float,
        };
        blackboard.Scratch.SSRSignal =
            graph.DeclareTransientFramebuffer(ResourceNames::SSRSignal, signalDesc);
        signalDesc.Attachments.Reset();
        signalDesc.DebugName = std::string(ResourceNames::SSRPreBlurred);
        blackboard.Scratch.SSRPreBlurred =
            graph.DeclareTransientFramebuffer(ResourceNames::SSRPreBlurred, signalDesc);
        signalDesc.DebugName = std::string(ResourceNames::SSRResolved);
        blackboard.Scratch.SSRResolved =
            graph.DeclareTransientFramebuffer(ResourceNames::SSRResolved, signalDesc);
        signalDesc.DebugName = std::string(ResourceNames::SSRDenoised);
        blackboard.Scratch.SSRDenoised =
            graph.DeclareTransientFramebuffer(ResourceNames::SSRDenoised, signalDesc);
    };

    auto ssr = Ref<SSRRenderPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    ssr->Init(initSpec); // compiles PostProcess_SSR + brings up the min-HZB generator
    ssr->SetEnabled(true);

    SSRUBOData ssrData{};
    ssrData.Projection = glm::perspectiveRH_NO(glm::radians(90.0f), 1.0f, 0.1f, 100.0f);
    ssrData.InverseProjection = glm::inverse(ssrData.Projection);
    ssrData.View = glm::mat4(1.0f);
    ssrData.RayParams = glm::vec4(32.0f, 10.0f, 0.5f, 0.25f);
    ssrData.ShadeParams = glm::vec4(0.0f, 0.6f, 0.1f, 4.0f); // Zero current trace contribution; imported history remains active
    ssrData.ScreenParams = glm::vec4(static_cast<f32>(kSize), static_cast<f32>(kSize),
                                     1.0f / static_cast<f32>(kSize), 1.0f / static_cast<f32>(kSize));
    ssrData.Flags = glm::vec4(0.0f);
    const glm::vec2 hzbUVFactor = ssr->GetHZBUVFactor();
    ssrData.HZBParams = glm::vec4(hzbUVFactor.x, hzbUVFactor.y, static_cast<f32>(ssr->GetHZBMipCount()), 1.0f);
    auto ssrUbo = UniformBuffer::Create(sizeof(SSRUBOData), 38);
    ssrUbo->SetData(&ssrData, sizeof(ssrData));
    ssr->SetSSRUBO(ssrUbo);
    ssr->SetTemporalSettings(true, kFeedback);

    auto producer = Ref<PatternProducerPass>::Create(
        patternTexture, blitShader, std::string(ResourceNames::SceneColor),
        std::string(ResourceNames::SceneColorTexture),
        [](FrameBlackboard& blackboard) -> RGFramebufferHandle&
        { return blackboard.Scene.SceneColor; });
    // The depth sampler is UNorm; resolve alpha is positive GL-convention
    // view depth. Use the projection/inverse pair the trace itself consumes.
    const glm::vec4 view = ssrData.InverseProjection * glm::vec4(0.0f, 0.0f, 2.0f * (128.0f / 255.0f) - 1.0f, 1.0f);
    const f32 viewDepth = -view.z / view.w;
    EXPECT_FALSE(RHI::RenderTargetRowsAreBottomUp());
    for (const auto& sample : std::array<glm::vec2, 5>{ glm::vec2(0.0f, 1.0f), glm::vec2(0.25f, 1.0f),
                                                        glm::vec2(0.625f, 1.0f), glm::vec2(1.0f, 1.0f), glm::vec2(0.0f, 10.0f) })
    {
        const f32 motion = sample.x;
        SCOPED_TRACE(motion);
        SCOPED_TRACE(sample.y);
        historyTexture = makeFloatTexture(glm::vec4(historySignal, viewDepth * sample.y));
        velocityTexture = makeFloatTexture({ motion / static_cast<f32>(kSize), 0.0f, 0.0f, 0.0f });
        ASSERT_NE(historyTexture, nullptr);
        ASSERT_NE(velocityTexture, nullptr);
        const auto rendered = RunSinglePassChain(kSize, producer, ssr, "SSRPass", ResourceNames::SSRColor, [](FrameBlackboard& blackboard, RGFramebufferHandle handle)
                                                 { blackboard.Post.SSRColor = handle; }, 6u);
        ASSERT_EQ(rendered.Num(), static_cast<sizet>(kSize) * kSize * 4u);
        const f32 moving = std::clamp((motion - 0.25f) / 0.75f, 0.0f, 1.0f);
        const f32 weight = sample.y > 2.0f ? 0.0f : kFeedback * (1.0f - moving);
        const glm::vec3 expected = glm::vec3(static_cast<f32>(kBase) / 255.0f) + historySignal * weight;
        int maxDifference = 0;
        for (u32 y = 8u; y < kSize - 8u; ++y)
            for (u32 x = 8u; x < kSize - 8u; ++x)
                for (u32 channel = 0u; channel < 3u; ++channel)
                {
                    const sizet index = (static_cast<sizet>(y) * kSize + x) * 4u + channel;
                    const int target = static_cast<int>(std::lround(expected[channel] * 255.0f));
                    maxDifference = std::max(maxDifference, std::abs(static_cast<int>(rendered[index]) - target));
                }
        EXPECT_LE(maxDifference, 2) << "signed history must follow the analytic motion/surface weight";
    }
    m_ExtraSetup = nullptr;
}

// =============================================================================
// Read the actual UI batch on Vulkan. Two shapes share one indexed draw.
TEST_F(VulkanPassSuite, StyledCardUsesThePulledStrideAndTopDownGradient)
{
    constexpr u32 size = 64;
    VulkanFrameArena::Get().BeginFrame(0);
    auto shader = Shader::Create("assets/shaders/Renderer2D_UI.glsl");
    ASSERT_TRUE(shader);
    ASSERT_EQ(shader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    auto atlas = MakeSolidTexture(size, 255, 255, 255, 255);
    ASSERT_TRUE(atlas);
    FramebufferSpecification spec;
    spec.Width = spec.Height = size;
    spec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::RED_INTEGER,
                         FramebufferTextureFormat::RG16F };
    auto target = Framebuffer::Create(spec);
    ASSERT_TRUE(target);

    UIShapeBatch batch;
    UIShape shape;
    shape.Fill = shape.End = { 0, 0, 0, 1 };
    batch.Append({ 0, 0 }, { 64, 64 }, shape, 7);
    shape.Fill = { 1, 0, 0, 1 };
    shape.End = { 0, 0, 1, 1 };
    shape.Radii = { 12, 0, 0, 0 };
    shape.Width = 3;
    shape.Border = { 0, 1, 0, 1 };
    // The outline's numbers sit past the old stride: a wrong one shows as a wrong shape.
    shape.Outline = UIOutline::Cut;
    batch.Append({ 8, 8 }, { 48, 48 }, shape, 19);
    auto vb = VertexBuffer::Create(8 * sizeof(UIShapeVertex));
    vb->SetData(VertexData{ batch.Data(), 8 * sizeof(UIShapeVertex) });
    u32 indices[] = { 0, 1, 2, 2, 3, 0, 4, 5, 6, 6, 7, 4 };
    auto vao = VertexArray::Create();
    vao->AddVertexBuffer(vb);
    vao->SetIndexBuffer(IndexBuffer::Create(indices, 12));
    const auto projection = RHI::AdjustProjectionForBackend(glm::ortho(0.0f, 64.0f, 64.0f, 0.0f, -1.0f, 1.0f));
    auto camera = UniformBuffer::Create(sizeof(projection), 0);
    camera->SetData(&projection, sizeof(projection));
    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    SubmitFrame([&]()
                {
        target->Bind();
        RenderCommand::SetViewport(0, 0, size, size);
        RenderCommand::SetDepthTest(false);
        RenderCommand::SetDepthMask(false);
        RenderCommand::SetBlendState(false);
        RenderCommand::DisableCulling();
        shader->Bind();
        camera->Bind();
        RenderCommand::BindTexture(0, atlas->GetRHIHandle());
        RenderCommand::BindTexture(1, atlas->GetRHIHandle());
        vao->Bind();
        RenderCommand::DrawIndexed(vao, 12);
        RHI::Barrier toRead{};
        toRead.Resource = target->GetColorAttachmentHandle(0);
        toRead.Before = RHI::Access::ColorAttachmentWrite;
        toRead.After = RHI::Access::ShaderSampleRead;
        api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toRead, 1 }); });
    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 1u);
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);
    TArray64<u8> pixels;
    ASSERT_TRUE(static_cast<VulkanFramebuffer*>(target.Raw())->GetColorAttachmentImage(0)->GetData(pixels, 0));
    ASSERT_EQ(pixels.Num(), size * size * 4);
    EXPECT_LT(pixels[(9 * size + 9) * 4 + 1], 5) << "top left cut away";
    EXPECT_GT(pixels[(9 * size + 54) * 4 + 1], 250) << "square top right border";
    EXPECT_GT(pixels[(15 * size + 32) * 4], 200) << "red at top";
    EXPECT_GT(pixels[(48 * size + 32) * 4 + 2], 200) << "blue at bottom";
}

// =============================================================================
// UIComposite: ClearAllAttachments over a mixed float/int MRT (this suite's
// sibling VulkanFramebuffer::ClearAllAttachments implementation exists for
// exactly this call — per-attachment transfer clears with exact layout-run
// transitions, entity-ID attachment to -1), then the FullscreenBlit of the
// upstream scene, then the one-shot 2D overlay callback under standard alpha
// blending.
//
// Contract: the blit must land the background exactly where the callback's
// half-alpha overlay does not change it fully — out = overlay*a + bg*(1-a),
// exact arithmetic — and the R32I entity attachment must read back -1
// everywhere (the clear is real, and the narrowed SetDrawBuffers({0}) scope
// kept both blended draws off the integer attachment).
// =============================================================================
TEST_F(VulkanPassSuite, UiCompositeClearsBlitsAndBlendsTheOverlayCallback)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    auto backgroundInput = MakeSolidTexture(kSize, 0, 0, 200, 255);
    ASSERT_NE(backgroundInput, nullptr);
    auto overlayTexture = MakeSolidTexture(kSize, 255, 0, 0, 128); // half-alpha red
    ASSERT_NE(overlayTexture, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));

    RenderGraph graph;
    graph.SetTransientMaterializationEnabled(true);
    auto& blackboard = graph.GetBlackboard();

    RGResourceDesc fbDesc;
    fbDesc.Kind = RGResourceHandle::Kind::Framebuffer;
    fbDesc.Format = RGResourceFormat::RGBA8UNorm;
    fbDesc.Width = kSize;
    fbDesc.Height = kSize;
    blackboard.Post.PostProcessColor =
        graph.DeclareTransientFramebuffer(ResourceNames::PostProcessColor, fbDesc);

    // Production's UIComposite target shape: colour + entity-ID + RG16F.
    FramebufferSpecification outputSpec;
    outputSpec.Width = kSize;
    outputSpec.Height = kSize;
    outputSpec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::RED_INTEGER,
                               FramebufferTextureFormat::RG16F };
    Ref<Framebuffer> outputFramebuffer = Framebuffer::Create(outputSpec);
    ASSERT_TRUE(outputFramebuffer);
    RGResourceDesc uiDesc;
    uiDesc.Kind = RGResourceHandle::Kind::Framebuffer;
    uiDesc.Width = kSize;
    uiDesc.Height = kSize;
    uiDesc.Attachments = { RGResourceFormat::RGBA8UNorm, RGResourceFormat::R32Int, RGResourceFormat::RG16Float };
    uiDesc.DebugName = std::string(ResourceNames::UIComposite);
    blackboard.Post.UIComposite =
        graph.DeclareTransientFramebuffer(ResourceNames::UIComposite, uiDesc, outputFramebuffer);

    auto uiComposite = Ref<UICompositeRenderPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    uiComposite->Init(initSpec);
    bool callbackRan = false;
    uiComposite->SetRenderCallback(
        [&]()
        {
            // The arbitrary blended 2D overlay: a half-alpha red fullscreen
            // blit through the same facade path Renderer2D uses.
            callbackRan = true;
            blitShader->Bind();
            RenderCommand::BindTexture(0, overlayTexture->GetRHIHandle());
            const auto va = MeshPrimitives::GetFullscreenTriangle();
            va->Bind();
            RenderCommand::DrawIndexed(va);
        });

    auto producer = Ref<PatternProducerPass>::Create(backgroundInput, blitShader);
    graph.AddNode(producer);
    graph.AddNode(uiComposite);
    graph.SetFinalPass("UICompositePass");
    graph.BuildFrameGraph();

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    SubmitFrame(
        [&]()
        {
            graph.Execute();

            RHI::Barrier colorToSampled{};
            colorToSampled.Resource = outputFramebuffer->GetColorAttachmentHandle(0);
            colorToSampled.Before = RHI::Access::ColorAttachmentWrite;
            colorToSampled.After = RHI::Access::ShaderSampleRead;
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &colorToSampled, 1 });
            // The entity attachment was only transfer-CLEARED as far as the
            // DRAWS are concerned — the narrowed draw-buffer scope never
            // contained it — so `Before` names the clear.
            //
            // That is deliberately the naive-but-reasonable declaration, and it
            // is not the whole truth: the attachment was still part of the
            // render pass instance, so vkCmdEndRendering's storeOp wrote it
            // too. Sync validation flagged exactly that as a WRITE_AFTER_WRITE
            // against the layout transition. IssueBarrierBatch now widens the
            // source scope from the TRACKED LAYOUT rather than trusting
            // `Before` alone (VulkanRendererAPI.cpp, the attachment-layout arm
            // beside the transfer one), which is what keeps a caller reasoning
            // about draws from having to reason about storeOps as well. Left
            // as-is on purpose: this is the case that pins that widening.
            RHI::Barrier entityToSampled{};
            entityToSampled.Resource = outputFramebuffer->GetColorAttachmentHandle(1);
            entityToSampled.Before = RHI::Access::TransferWrite;
            entityToSampled.After = RHI::Access::ShaderSampleRead;
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &entityToSampled, 1 });
        });

    EXPECT_TRUE(producer->DidDraw);
    EXPECT_TRUE(callbackRan) << "Execute must invoke the one-shot overlay callback";
    EXPECT_TRUE(uiComposite->GetTarget()) << "UIComposite early-returned (output resolve guard)";
    for (const auto& failure : graph.GetResolveFailures())
    {
        ADD_FAILURE() << "UIComposite resolve failure: pass='" << failure.PassName.ToView() << "' reason='"
                      << failure.Reason.ToView() << "' x" << failure.Count;
    }
    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 3u) << "producer + background blit + overlay draw";
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);

    auto* vkOutput = static_cast<VulkanFramebuffer*>(outputFramebuffer.Raw());
    TArray64<u8> rendered;
    ASSERT_TRUE(vkOutput->GetColorAttachmentImage(0)->GetData(rendered, 0));
    ASSERT_EQ(rendered.Num(), static_cast<sizet>(kSize) * kSize * 4);
    // out = overlay * a + background * (1 - a), a = 128/255:
    //   R = 1.0   * 0.502 = 0.502 -> 128
    //   B = 0.784 * 0.498 = 0.390 -> 100
    for (const auto& [x, y] : { std::pair<u32, u32>{ 16, 16 }, { 64, 64 }, { 110, 110 } })
    {
        const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
        EXPECT_NEAR(static_cast<int>(rendered[i]), 128, 3) << "overlay red at (" << x << "," << y << ")";
        EXPECT_LE(static_cast<int>(rendered[i + 1]), 3);
        EXPECT_NEAR(static_cast<int>(rendered[i + 2]), 100, 3) << "background blue at (" << x << "," << y << ")";
    }

    // The R32I entity attachment reads back the -1 clear everywhere probed.
    TArray64<u8> entityBytes;
    ASSERT_TRUE(vkOutput->GetColorAttachmentImage(1)->GetData(entityBytes, 0));
    ASSERT_EQ(entityBytes.Num(), static_cast<sizet>(kSize) * kSize * 4);
    const auto* entityIds = reinterpret_cast<const i32*>(entityBytes.GetData());
    for (const auto& [x, y] : { std::pair<u32, u32>{ 0, 0 }, { 64, 64 }, { 127, 127 } })
    {
        EXPECT_EQ(entityIds[static_cast<sizet>(y) * kSize + x], -1)
            << "ClearAllAttachments must clear the integer attachment to the -1 sentinel at (" << x << "," << y
            << ")";
    }

    EXPECT_EQ(api.GetUnimplementedStubHitCount(), 0u)
        << "the mixed int/float clear must ride the real ClearAllAttachments implementation";
}

// =============================================================================
// OITPrepare (#691): the clears + depth-seed pass, in two chains.
//
// Chain A (scene HAS a blit-compatible depth): the producer authors depth 0.0
// into the scene FB, OITPreparePass clears accum -> (0,0,0,0) / revealage ->
// (1,0,0,0) via ClearFramebufferColorAttachment and SEEDS the OIT depth by
// BlitFramebuffer(Depth, Nearest) — then a probe draw at NDC z = 0.5 with the
// depth test ON must be BLOCKED (0.5 < 0.0 fails Less), leaving accum at its
// clear.
//
// Chain B (scene has NO depth): the fallback ClearFramebufferDepth(1.0) runs
// instead, and the SAME probe passes (0.5 < 1.0), landing the pattern in
// accum. The pair is differential: only the seeded-vs-fallback depth content
// separates the two chains, so it pins the blit's COPIED VALUES and the
// fallback clear at once — no depth readback needed.
// =============================================================================
TEST_F(VulkanPassSuite, OitPrepareClearsTargetsAndSeedsDepthFromTheScene)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    auto patternTexture = MakeSolidTexture(kSize, 200, 40, 90, 255);
    ASSERT_NE(patternTexture, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));

    // The probe's own geometry: a fullscreen triangle at NDC z = 0.5 (the
    // V3 20-byte {pos3, uv2} stream FullscreenBlit's pull branch reads).
    constexpr f32 kProbeZ = 0.5f;
    const f32 probeVertices[] = {
        -1.0f, -1.0f, kProbeZ, 0.0f, 0.0f,
        3.0f, -1.0f, kProbeZ, 2.0f, 0.0f,
        -1.0f, 3.0f, kProbeZ, 0.0f, 2.0f
    };
    u32 probeIndices[] = { 0u, 1u, 2u }; // IndexBuffer::Create takes a non-const u32*
    auto probeVB = VertexBuffer::Create(probeVertices, sizeof(probeVertices));
    auto probeIB = IndexBuffer::Create(probeIndices, 3);
    auto probeVA = VertexArray::Create();
    probeVA->AddVertexBuffer(probeVB);
    probeVA->SetIndexBuffer(probeIB);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u32 stubsBefore = api.GetUnimplementedStubHitCount();

    struct ChainResult
    {
        TArray64<u8> Accum;     // RGBA16F raw halfs
        TArray64<u8> Revealage; // RG16F raw halfs
    };

    const auto runChain = [&](bool sceneHasDepth) -> ChainResult
    {
        ChainResult result;

        RenderGraph graph;
        graph.SetTransientMaterializationEnabled(true);
        auto& blackboard = graph.GetBlackboard();

        // Caller-backed scene FB — with or without the blit-compatible depth.
        FramebufferSpecification sceneSpec;
        sceneSpec.Width = kSize;
        sceneSpec.Height = kSize;
        if (sceneHasDepth)
            sceneSpec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::Depth };
        else
            sceneSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
        Ref<Framebuffer> sceneFramebuffer = Framebuffer::Create(sceneSpec);
        EXPECT_TRUE(sceneFramebuffer);

        RGResourceDesc sceneDesc;
        sceneDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        sceneDesc.Format = RGResourceFormat::RGBA8UNorm;
        sceneDesc.Width = kSize;
        sceneDesc.Height = kSize;
        blackboard.Scene.SceneColor =
            graph.DeclareTransientFramebuffer(ResourceNames::SceneColor, sceneDesc, sceneFramebuffer);
        if (sceneHasDepth)
        {
            blackboard.Scene.SceneDepthAttachment = graph.CreateFramebufferDepthAttachmentView(
                ResourceNames::SceneDepthAttachment, blackboard.Scene.SceneColor);
        }

        // Caller-backed OIT MRT FB (production shape: RGBA32F + RG16F + D24S8, #1468).
        FramebufferSpecification oitSpec;
        oitSpec.Width = kSize;
        oitSpec.Height = kSize;
        oitSpec.Attachments = { RenderGraph::ToFramebufferFormat(kOITAccumFormat), FramebufferTextureFormat::RG16F,
                                FramebufferTextureFormat::Depth };
        Ref<Framebuffer> oitFramebuffer = Framebuffer::Create(oitSpec);
        EXPECT_TRUE(oitFramebuffer);

        RGResourceDesc oitDesc;
        oitDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        oitDesc.Width = kSize;
        oitDesc.Height = kSize;
        oitDesc.Attachments = { kOITAccumFormat, RGResourceFormat::RG16Float, RGResourceFormat::Depth24Stencil8 };
        const auto oitHandle = graph.DeclareTransientFramebuffer(ResourceNames::OITBuffer, oitDesc, oitFramebuffer);
        blackboard.OIT.OITBuffer = oitHandle;
        blackboard.OIT.OITAccum = graph.CreateFramebufferAttachmentView(ResourceNames::OITAccum, oitHandle, 0u);
        blackboard.OIT.OITRevealage =
            graph.CreateFramebufferAttachmentView(ResourceNames::OITRevealage, oitHandle, 1u);
        blackboard.OIT.OITDepthAttachment =
            graph.CreateFramebufferDepthAttachmentView(ResourceNames::OITDepthAttachment, oitHandle);

        auto producer = Ref<PatternProducerPass>::Create(
            patternTexture, blitShader, std::string(ResourceNames::SceneColor),
            std::string(ResourceNames::SceneColorTexture),
            [](FrameBlackboard& board) -> RGFramebufferHandle&
            { return board.Scene.SceneColor; });
        producer->ClearTargetFirst = true;
        producer->WriteDepth = sceneHasDepth;
        // OITPrepare consumes the scene through its DEPTH VIEW (transfer
        // source), not a versioned colour read — without the side-effect
        // mark the reachability cull drops the producer.
        producer->TreatAsSideEffecting = true;

        auto prepare = Ref<OITPrepareRenderPass>::Create();
        FramebufferSpecification initSpec;
        initSpec.Width = kSize;
        initSpec.Height = kSize;
        prepare->Init(initSpec);
        prepare->SetEnabled(true);
        prepare->SetHasContributors(true);

        graph.AddNode(producer);
        graph.AddNode(prepare);
        graph.SetFinalPass("OITPreparePass");
        graph.BuildFrameGraph();

        SubmitFrame(
            [&]()
            {
                graph.Execute();

                // --- probe draw (a test instrument, not a pass) ------------
                // Depth-test the seeded/fallback OIT depth at NDC z = 0.5:
                // blocked by the seed (0.0), passed by the fallback (1.0).
                oitFramebuffer->Bind();
                RenderCommand::SetViewport(0, 0, kSize, kSize);
                RenderCommand::SetDepthTest(true);
                RenderCommand::SetDepthMask(false);
                RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
                RenderCommand::SetBlendState(false);
                RenderCommand::DisableCulling();
                blitShader->Bind();
                RenderCommand::BindTexture(0, patternTexture->GetRHIHandle());
                probeVA->Bind();
                RenderCommand::DrawIndexed(probeVA);
                oitFramebuffer->Unbind();
                RenderCommand::SetDepthTest(false);
                RenderCommand::SetDepthFunc(RHI::CompareOp::Less);

                // Readback barriers: both OIT color attachments were last in
                // the probe's rendering scope (attachment writes).
                std::array<RHI::Barrier, 2> toSampled{};
                toSampled[0].Resource = oitFramebuffer->GetColorAttachmentHandle(0);
                toSampled[0].Before = RHI::Access::ColorAttachmentWrite;
                toSampled[0].After = RHI::Access::ShaderSampleRead;
                toSampled[1].Resource = oitFramebuffer->GetColorAttachmentHandle(1);
                toSampled[1].Before = RHI::Access::ColorAttachmentWrite;
                toSampled[1].After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span<const RHI::Barrier>{ toSampled });
            });

        EXPECT_TRUE(producer->DidDraw) << "producer early-returned (sceneHasDepth=" << sceneHasDepth << ")";
        for (const auto& failure : graph.GetResolveFailures())
        {
            ADD_FAILURE() << "OITPrepare resolve failure: pass='" << failure.PassName.ToView() << "' reason='"
                          << failure.Reason.ToView() << "' x" << failure.Count;
        }

        auto* vkOit = static_cast<VulkanFramebuffer*>(oitFramebuffer.Raw());
        EXPECT_TRUE(vkOit->GetColorAttachmentImage(0)->GetData(result.Accum, 0));
        EXPECT_TRUE(vkOit->GetColorAttachmentImage(1)->GetData(result.Revealage, 0));
        return result;
    };

    const ChainResult seeded = runChain(true);
    const ChainResult fallback = runChain(false);

    ASSERT_EQ(seeded.Accum.Num(), static_cast<sizet>(kSize) * kSize * 16); // RGBA32F, kOITAccumFormat
    ASSERT_EQ(seeded.Revealage.Num(), static_cast<sizet>(kSize) * kSize * 4);
    ASSERT_EQ(fallback.Accum.Num(), static_cast<sizet>(kSize) * kSize * 16);

    const auto accumTexel = [&](const ChainResult& r, u32 x, u32 y)
    {
        std::array<f32, 4> texel{};
        std::memcpy(texel.data(), r.Accum.GetData() + (static_cast<sizet>(y) * kSize + x) * sizeof(texel), sizeof(texel));
        return texel;
    };
    const auto revealageTexel = [&](const ChainResult& r, u32 x, u32 y)
    {
        const auto* halves = reinterpret_cast<const u16*>(r.Revealage.GetData());
        const sizet base = (static_cast<sizet>(y) * kSize + x) * 2;
        return HalfToFloat(halves[base]);
    };

    for (const auto& [x, y] : { std::pair<u32, u32>{ 5, 5 }, { 64, 64 }, { 120, 120 } })
    {
        // Chain A: the seeded depth (0.0) blocks the z=0.5 probe — accum
        // keeps the (0,0,0,0) clear, revealage the (1,...) clear.
        const auto blocked = accumTexel(seeded, x, y);
        EXPECT_NEAR(blocked[0], 0.0f, 1e-3f) << "seeded chain accum.r at (" << x << "," << y << ")";
        EXPECT_NEAR(blocked[3], 0.0f, 1e-3f) << "seeded chain accum.a at (" << x << "," << y << ")";
        EXPECT_NEAR(revealageTexel(seeded, x, y), 1.0f, 1e-3f)
            << "revealage clear at (" << x << "," << y << ")";

        // Chain B: the fallback depth clear (1.0) admits the probe — accum
        // takes the pattern (200,40,90)/255.
        const auto passed = accumTexel(fallback, x, y);
        EXPECT_NEAR(passed[0], 200.0f / 255.0f, 0.01f) << "fallback chain accum.r at (" << x << "," << y << ")";
        EXPECT_NEAR(passed[1], 40.0f / 255.0f, 0.01f) << "fallback chain accum.g at (" << x << "," << y << ")";
        EXPECT_NEAR(passed[2], 90.0f / 255.0f, 0.01f) << "fallback chain accum.b at (" << x << "," << y << ")";
        EXPECT_NEAR(revealageTexel(fallback, x, y), 1.0f, 1e-3f)
            << "fallback revealage clear at (" << x << "," << y << ")";
    }

    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore)
        << "OITPrepare must ride the real clears + depth blit, not stubs";
}

// =============================================================================
// FluidComposite (#691), two halves:
//
// (a) PASS-LEVEL FLOOR: the composite's Execute gates on its intermediates
//     partner's RanThisFrame() — and FluidIntermediatesPass::Execute cannot
//     reach `m_RanThisFrame = true` on this backend yet (its targets come
//     from the raw texture/FBO facade family, still UnimplementedStub — the
//     documented raw-FBO gap). The floor pins that the composite
//     DECLARES its graph resources with a pending draw and then early-outs
//     cleanly, leaving the scene untouched — the same "documented floor"
//     shape FluidIntermediates itself pinned earlier.
//
// (b) SHADER-LEVEL REFRACTION PASSTHROUGH: the composite's V3 draw with the
//     REAL FluidComposite.glsl (its pull branch is this batch's sibling
//     change), driven directly with imported stand-ins: fluid depth 0 in the
//     top band (-> discard, scene EXACT) and 0.251 m in the bottom band with
//     thickness 0 (-> transmittance exp(0)=1, refraction offset 0, so the
//     copied scene passes through modulo the ~2% head-on Fresnel mix with
//     the sky-tint fallback). CopyImageSubData seeds the refraction copy —
//     the composite's production snapshot path.
// =============================================================================
TEST_F(VulkanPassSuite, FluidCompositeFloorsWithoutIntermediatesAndPassesRefractionThrough)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    auto patternTexture = MakeSolidTexture(kSize, 200, 40, 90, 255);
    ASSERT_NE(patternTexture, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());

    // ---- (a) the pass-level floor ------------------------------------------
    FramebufferSpecification sceneSpec;
    sceneSpec.Width = kSize;
    sceneSpec.Height = kSize;
    sceneSpec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::Depth };
    Ref<Framebuffer> sceneFramebuffer = Framebuffer::Create(sceneSpec);
    ASSERT_TRUE(sceneFramebuffer);

    {
        RenderGraph graph;
        graph.SetTransientMaterializationEnabled(true);
        auto& blackboard = graph.GetBlackboard();

        RGResourceDesc sceneDesc;
        sceneDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        sceneDesc.Format = RGResourceFormat::RGBA8UNorm;
        sceneDesc.Width = kSize;
        sceneDesc.Height = kSize;
        blackboard.Scene.SceneColor =
            graph.DeclareTransientFramebuffer(ResourceNames::SceneColor, sceneDesc, sceneFramebuffer);
        blackboard.Scene.SceneColorTexture =
            graph.CreateFramebufferAttachmentView(ResourceNames::SceneColorTexture, blackboard.Scene.SceneColor, 0u);
        blackboard.Scene.SceneDepthAttachment = graph.CreateFramebufferDepthAttachmentView(
            ResourceNames::SceneDepthAttachment, blackboard.Scene.SceneColor);

        RGResourceDesc depthSnapshotDesc;
        depthSnapshotDesc.Kind = RGResourceHandle::Kind::Texture2D;
        depthSnapshotDesc.Format = RGResourceFormat::Depth24Stencil8;
        depthSnapshotDesc.Width = kSize;
        depthSnapshotDesc.Height = kSize;
        blackboard.Scene.FluidSceneDepthSnapshot =
            graph.AllocateTransientTextureHandle("FluidSceneDepthSnapshot", depthSnapshotDesc);

        RGResourceDesc refractionDesc;
        refractionDesc.Kind = RGResourceHandle::Kind::Texture2D;
        refractionDesc.Format = RGResourceFormat::RGBA16Float;
        refractionDesc.Width = kSize;
        refractionDesc.Height = kSize;
        refractionDesc.DebugName = "FluidRefraction";
        blackboard.Scratch.FluidRefraction = graph.AllocateTransientTextureHandle("FluidRefraction", refractionDesc);

        // A pending draw makes HasPendingDraws() true, so the composite's
        // Setup declares everything — but the intermediates pass was never
        // Init'd and cannot run its body (the raw-FBO stub family), so
        // RanThisFrame() stays false and the composite's Execute early-outs.
        auto intermediates = Ref<FluidIntermediatesPass>::Create();
        FluidRenderData pendingDraw{};
        pendingDraw.ParticleUpperBound = 16u;
        intermediates->SetFrameDraws({ pendingDraw });

        auto composite = Ref<FluidCompositePass>::Create();
        FramebufferSpecification initSpec;
        initSpec.Width = kSize;
        initSpec.Height = kSize;
        composite->Init(initSpec);
        composite->SetEnabled(true);
        composite->SetIntermediatesPass(intermediates);
        ASSERT_TRUE(composite->IsReadyForExecution())
            << "FluidComposite.glsl must compile through shaderc — its OLO_VULKAN pull branch";

        auto producer = Ref<PatternProducerPass>::Create(
            patternTexture, blitShader, std::string(ResourceNames::SceneColor),
            std::string(ResourceNames::SceneColorTexture),
            [](FrameBlackboard& board) -> RGFramebufferHandle&
            { return board.Scene.SceneColor; });
        // The composite reads the fixture-minted v0 attachment views, which
        // the cull does not chain to the producer's new version — keep the
        // producer via the side-effect mark (the floor's premise is that the
        // COMPOSITE early-outs, not that the scene is empty).
        producer->TreatAsSideEffecting = true;

        graph.AddNode(producer);
        graph.AddNode(Ref<SceneAttachmentSnapshotPass>::Create(nullptr, SceneAttachmentSnapshotPass::Attachment::FluidDepth));
        graph.AddNode(composite);
        graph.SetFinalPass("FluidCompositePass");
        graph.BuildFrameGraph();
        const auto* accesses = graph.GetDeclaredPassAccesses("FluidCompositePass");
        ASSERT_NE(accesses, nullptr);
        EXPECT_TRUE(std::ranges::any_of(*accesses, [](const RGAccessDeclaration& access)
                                        { return !access.IsWrite && access.ResourceName == "FluidSceneDepthSnapshot"; }));
        EXPECT_TRUE(graph.GetFramebufferHandle("SceneColor@FluidCompositePass").IsValid())
            << "the composite Setup must publish its output before Execute gates on intermediates";
        EXPECT_TRUE(graph.ValidateCompiledResourceHazards().IsEmpty());

        SubmitFrame(
            [&]()
            {
                graph.Execute();

                RHI::Barrier toSampled{};
                toSampled.Resource = sceneFramebuffer->GetColorAttachmentHandle(0);
                toSampled.Before = RHI::Access::ColorAttachmentWrite;
                toSampled.After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
            });

        EXPECT_TRUE(producer->DidDraw);
        EXPECT_FALSE(intermediates->RanThisFrame())
            << "the raw-FBO stub family must still gate the intermediates body (this floor's premise)";

        TArray64<u8> rendered;
        auto* vkScene = static_cast<VulkanFramebuffer*>(sceneFramebuffer.Raw());
        ASSERT_TRUE(vkScene->GetColorAttachmentImage(0)->GetData(rendered, 0));
        const sizet centre = ((static_cast<sizet>(64) * kSize) + 64) * 4;
        EXPECT_EQ(rendered[centre + 0], 200) << "the gated composite must leave the scene untouched";
        EXPECT_EQ(rendered[centre + 1], 40);
        EXPECT_EQ(rendered[centre + 2], 90);
    }

    // ---- (b) the shader-level refraction passthrough -----------------------
    // Stand-ins: fluid depth split at row 64 (top r=0 -> discard, bottom
    // r=64/255 = 0.251 m of view depth), thickness 0 everywhere, scene depth
    // far (1.0).
    auto fluidDepthTexture = MakeHorizontalSplitTexture(kSize, 64, { 0, 0, 0, 255 }, { 64, 0, 0, 255 });
    auto fluidThicknessTexture = MakeSolidTexture(kSize, 0, 0, 0, 0);
    auto sceneDepthTexture = MakeSolidTexture(kSize, 255, 255, 255, 255);
    auto refractionTexture = MakeSolidTexture(kSize, 0, 0, 0, 0);
    ASSERT_TRUE(fluidDepthTexture && fluidThicknessTexture && sceneDepthTexture && refractionTexture);

    auto compositeShader = Shader::Create("assets/shaders/FluidComposite.glsl");
    ASSERT_TRUE(compositeShader);
    ASSERT_EQ(compositeShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    // CameraUBO: eye at origin looking down -Z (identity view), standard
    // perspective — the fragment only uses P00/P11 for view reconstruction,
    // the window-depth guard, and the velocity reprojection (xy, unused by
    // the contracts).
    const glm::mat4 projection = glm::perspective(glm::radians(45.0f), 1.0f, 0.1f, 100.0f);
    ShaderBindingLayout::CameraUBO cameraData{};
    cameraData.ViewProjection = projection;
    cameraData.View = glm::mat4(1.0f);
    cameraData.Projection = projection;
    cameraData.Position = glm::vec3(0.0f);
    cameraData.PrevViewProjection = projection;
    cameraData.RenderOrigin = glm::vec3(0.0f);
    auto cameraUbo = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());

    UBOStructures::FluidRenderUBO fluidUbo{};
    fluidUbo.TintRadius = glm::vec4(0.5f, 0.5f, 0.5f, 0.1f);
    fluidUbo.AbsorptionParams = glm::vec4(0.45f, 0.06f, 0.01f, 1.0f);
    fluidUbo.FoamParams = glm::vec4(3.0f, 1.0f, 0.0f, 0.0f);
    fluidUbo.SmoothParams = glm::vec4(0.0f, 0.4f, 0.1f, 100.0f);
    fluidUbo.ScreenParams = glm::vec4(static_cast<f32>(kSize), static_cast<f32>(kSize),
                                      1.0f / static_cast<f32>(kSize), 1.0f / static_cast<f32>(kSize));
    fluidUbo.Counts = glm::uvec4(16u, 7u, 0u, 0u); // z = 0: no environment map — sky-tint fallback
    auto fluidRenderUbo = UniformBuffer::Create(UBOStructures::FluidRenderUBO::GetSize(),
                                                ShaderBindingLayout::UBO_FLUID_RENDER);
    fluidRenderUbo->SetData(&fluidUbo, UBOStructures::FluidRenderUBO::GetSize());

    FramebufferSpecification outSpec;
    outSpec.Width = kSize;
    outSpec.Height = kSize;
    outSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    Ref<Framebuffer> outputFramebuffer = Framebuffer::Create(outSpec);
    ASSERT_TRUE(outputFramebuffer);

    SubmitFrame(
        [&]()
        {
            // Seed the scene into the output, snapshot it as the refraction
            // copy (the composite's production CopyImageSubData path), then
            // run the composite draw over it.
            outputFramebuffer->Bind();
            RenderCommand::SetViewport(0, 0, kSize, kSize);
            RenderCommand::SetDepthTest(false);
            RenderCommand::SetDepthMask(false);
            RenderCommand::SetBlendState(false);
            RenderCommand::DisableCulling();
            blitShader->Bind();
            RenderCommand::BindTexture(0, patternTexture->GetRHIHandle());
            const auto tri = MeshPrimitives::GetFullscreenTriangle();
            tri->Bind();
            RenderCommand::DrawIndexed(tri);

            RenderCommand::CopyImageSubData(outputFramebuffer->GetColorAttachmentHandle(0),
                                            RendererAPI::TextureTargetType::Texture2D,
                                            refractionTexture->GetRHIHandle(),
                                            RendererAPI::TextureTargetType::Texture2D, kSize, kSize);

            compositeShader->Bind();
            RenderCommand::BindTexture(ShaderBindingLayout::TEX_FLUID_DEPTH, fluidDepthTexture->GetRHIHandle());
            RenderCommand::BindTexture(ShaderBindingLayout::TEX_FLUID_THICKNESS,
                                       fluidThicknessTexture->GetRHIHandle());
            RenderCommand::BindTexture(ShaderBindingLayout::TEX_WATER_DEPTH, sceneDepthTexture->GetRHIHandle());
            RenderCommand::BindTexture(ShaderBindingLayout::TEX_WATER_REFRACTION, refractionTexture->GetRHIHandle());
            tri->Bind();
            RenderCommand::DrawIndexed(tri);

            RHI::Barrier toSampled{};
            toSampled.Resource = outputFramebuffer->GetColorAttachmentHandle(0);
            toSampled.Before = RHI::Access::ColorAttachmentWrite;
            toSampled.After = RHI::Access::ShaderSampleRead;
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
        });
    // Counters reset per recording bracket — absolute counts for THIS submit.
    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 2u) << "seed draw + composite draw must both prepare";
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);

    TArray64<u8> rendered;
    auto* vkOut = static_cast<VulkanFramebuffer*>(outputFramebuffer.Raw());
    ASSERT_TRUE(vkOut->GetColorAttachmentImage(0)->GetData(rendered, 0));
    ASSERT_EQ(rendered.Num(), static_cast<sizet>(kSize) * kSize * 4);

    const auto px = [&](u32 x, u32 y)
    {
        const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
        return std::array<int, 3>{ rendered[i], rendered[i + 1], rendered[i + 2] };
    };

    // Top band (fluid depth 0): the discard path — scene EXACT.
    const auto discarded = px(64, 32);
    EXPECT_EQ(discarded[0], 200) << "no-fluid pixels must discard (scene untouched)";
    EXPECT_EQ(discarded[1], 40);
    EXPECT_EQ(discarded[2], 90);

    // Bottom band (uniform 0.251 m fluid, thickness 0): transmittance
    // exp(0) = 1 and a zero refraction offset pass the copied scene through;
    // the only shift is the head-on Fresnel (~0.02) mix with the sky-tint
    // fallback mix((0.35,0.45,0.60), Tint=0.5, 0.35) = (0.4025,0.4675,0.565):
    //   r = 0.98*0.7843 + 0.02*0.4025 = 0.777  -> 198
    //   g = 0.98*0.1569 + 0.02*0.4675 = 0.163  -> 42
    //   b = 0.98*0.3529 + 0.02*0.565  = 0.357  -> 91
    const auto lit = px(64, 96);
    EXPECT_NEAR(lit[0], 198, 4) << "zero-thickness fluid must pass the refraction copy through";
    EXPECT_NEAR(lit[1], 42, 4);
    EXPECT_NEAR(lit[2], 91, 4);
}

// =============================================================================
// Overdraw (#691), two halves:
//
// (a) PASS-LEVEL: the REAL OverdrawRenderPass through the graph with an
//     EMPTY SceneRenderPass bucket — the replay plumbing runs end to end
//     (accum FB creation + ClearAllAttachments, SetOverdrawActive toggles,
//     bucket execute, heat-map draw) and a zero count maps to exact black.
//     A REAL bucket replay needs scene draw packets (V1 vertex pull + the
//     CommandDispatch packet path + the overdraw shader swap + camera /
//     instance SSBO state) — that is port-order item 10's machinery, so
//     constructing one here would be disproportionate; the empty-bucket run
//     + the ramp half below pin everything this pass owns itself.
//
// (b) SHADER-LEVEL HEAT RAMP: PostProcess_OverdrawHeatmap.glsl (pull branch
//     added this batch) over an imported count texture — the ramp's blue /
//     green / red anchors at counts 2.5 / 5 / 10 out of kMaxLayers = 10.
// =============================================================================
TEST_F(VulkanPassSuite, OverdrawRunsTheEmptyReplayAndMapsCountsToHeatColours)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());

    // ---- (a) the pass through the graph ------------------------------------
    FramebufferSpecification outSpec;
    outSpec.Width = kSize;
    outSpec.Height = kSize;
    outSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    Ref<Framebuffer> outputFramebuffer = Framebuffer::Create(outSpec);
    ASSERT_TRUE(outputFramebuffer);

    SceneRenderPass emptyScenePass; // ctor is inert; its bucket stays empty

    auto overdraw = Ref<OverdrawRenderPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    overdraw->Init(initSpec);
    ASSERT_TRUE(overdraw->IsReadyForExecution())
        << "PostProcess_OverdrawHeatmap.glsl must compile through shaderc — its OLO_VULKAN pull branch";
    overdraw->SetEnabled(true);
    overdraw->SetScenePass(&emptyScenePass);

    {
        RenderGraph graph;
        graph.SetTransientMaterializationEnabled(true);
        auto& blackboard = graph.GetBlackboard();

        RGResourceDesc fbDesc;
        fbDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        fbDesc.Format = RGResourceFormat::RGBA8UNorm;
        fbDesc.Width = kSize;
        fbDesc.Height = kSize;
        blackboard.Post.OverdrawColor =
            graph.DeclareTransientFramebuffer(ResourceNames::OverdrawColor, fbDesc, outputFramebuffer);

        graph.AddNode(overdraw);
        graph.SetFinalPass("OverdrawPass");
        graph.BuildFrameGraph();

        SubmitFrame(
            [&]()
            {
                graph.Execute();

                RHI::Barrier toSampled{};
                toSampled.Resource = outputFramebuffer->GetColorAttachmentHandle(0);
                toSampled.Before = RHI::Access::ColorAttachmentWrite;
                toSampled.After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
            });

        EXPECT_TRUE(overdraw->GetTarget()) << "the pass early-returned";
        for (const auto& failure : graph.GetResolveFailures())
        {
            ADD_FAILURE() << "Overdraw resolve failure: pass='" << failure.PassName.ToView() << "' reason='"
                          << failure.Reason.ToView() << "' x" << failure.Count;
        }
        // Counters reset per recording bracket — absolute count for this submit.
        EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 1u)
            << "exactly the heat-map draw (the replayed bucket is empty)";
        EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);

        TArray64<u8> rendered;
        auto* vkOut = static_cast<VulkanFramebuffer*>(outputFramebuffer.Raw());
        ASSERT_TRUE(vkOut->GetColorAttachmentImage(0)->GetData(rendered, 0));
        for (const auto& [x, y] : { std::pair<u32, u32>{ 3, 3 }, { 64, 64 }, { 124, 124 } })
        {
            const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
            EXPECT_EQ(rendered[i + 0], 0) << "HeatColor(0) is black at (" << x << "," << y << ")";
            EXPECT_EQ(rendered[i + 1], 0);
            EXPECT_EQ(rendered[i + 2], 0);
            EXPECT_EQ(rendered[i + 3], 255);
        }
    }

    // ---- (b) the analytic heat ramp ----------------------------------------
    // Count stand-in: three vertical thirds at 2.5 / 5 / 10 layers. The
    // sampler reads .r; an RGBA8 import cannot hold >1, so bake the counts
    // through kMaxLayers-scaled values instead: the shader divides by 10, so
    // r = 64/255 = 0.251 (t=0.025)... — too coarse. Use an RGBA16F texture
    // written raw instead: SetData accepts the client format of the spec.
    TextureSpecification countSpec;
    countSpec.Width = kSize;
    countSpec.Height = kSize;
    countSpec.Format = ImageFormat::RGBA32F;
    countSpec.GenerateMips = false;
    auto countTexture = Texture2D::Create(countSpec);
    ASSERT_TRUE(countTexture);
    {
        std::vector<f32> counts(static_cast<sizet>(kSize) * kSize * 4, 0.0f);
        for (u32 y = 0; y < kSize; ++y)
        {
            for (u32 x = 0; x < kSize; ++x)
            {
                const f32 count = x < kSize / 3 ? 2.5f : (x < (2 * kSize) / 3 ? 5.0f : 10.0f);
                counts[(static_cast<sizet>(y) * kSize + x) * 4] = count;
            }
        }
        countTexture->SetData(counts.data(), static_cast<u32>(counts.size() * sizeof(f32)));
    }

    auto heatmapShader = Shader::Create("assets/shaders/PostProcess_OverdrawHeatmap.glsl");
    ASSERT_TRUE(heatmapShader);
    ASSERT_EQ(heatmapShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    FramebufferSpecification rampSpec;
    rampSpec.Width = kSize;
    rampSpec.Height = kSize;
    rampSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    Ref<Framebuffer> rampFramebuffer = Framebuffer::Create(rampSpec);
    ASSERT_TRUE(rampFramebuffer);

    SubmitFrame(
        [&]()
        {
            rampFramebuffer->Bind();
            RenderCommand::SetViewport(0, 0, kSize, kSize);
            RenderCommand::SetDepthTest(false);
            RenderCommand::SetDepthMask(false);
            RenderCommand::SetBlendState(false);
            RenderCommand::DisableCulling();
            heatmapShader->Bind();
            RenderCommand::BindTexture(0, countTexture->GetRHIHandle());
            const auto tri = MeshPrimitives::GetFullscreenTriangle();
            tri->Bind();
            RenderCommand::DrawIndexed(tri);
            rampFramebuffer->Unbind();

            RHI::Barrier toSampled{};
            toSampled.Resource = rampFramebuffer->GetColorAttachmentHandle(0);
            toSampled.Before = RHI::Access::ColorAttachmentWrite;
            toSampled.After = RHI::Access::ShaderSampleRead;
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
        });

    TArray64<u8> ramp;
    auto* vkRamp = static_cast<VulkanFramebuffer*>(rampFramebuffer.Raw());
    ASSERT_TRUE(vkRamp->GetColorAttachmentImage(0)->GetData(ramp, 0));

    const auto rampPx = [&](u32 x)
    {
        const sizet i = (static_cast<sizet>(64) * kSize + x) * 4;
        return std::array<int, 3>{ ramp[i], ramp[i + 1], ramp[i + 2] };
    };
    // count 2.5 -> t = 0.25 -> pure blue; 5 -> t = 0.5 -> pure green;
    // 10 -> t = 1.0 -> pure red (the CPU-mirrored OverdrawHeatmap ramp).
    const auto blue = rampPx(20);
    EXPECT_NEAR(blue[0], 0, 3);
    EXPECT_NEAR(blue[1], 0, 3);
    EXPECT_NEAR(blue[2], 255, 3) << "2.5 of 10 layers must be the pure-blue anchor";
    const auto green = rampPx(64);
    EXPECT_NEAR(green[0], 0, 3);
    EXPECT_NEAR(green[1], 255, 3) << "5 of 10 layers must be the pure-green anchor";
    EXPECT_NEAR(green[2], 0, 3);
    const auto red = rampPx(120);
    EXPECT_NEAR(red[0], 255, 3) << "10 of 10 layers must be the pure-red anchor";
    EXPECT_NEAR(red[1], 0, 3);
    EXPECT_NEAR(red[2], 0, 3);
}

namespace
{
    // CPU mirror of the DeferredLighting analytic contract's shader terms
    // (PBRCommon.glsl cookTorranceBRDF + calculateLightContribution +
    // calculateSimpleAmbient; DeferredLightingShared.glsl composition). Kept
    // formula-identical INCLUDING the epsilons so the expected pixel is
    // computed, not tuned.
    glm::vec3 MirrorDeferredLitPixel(const glm::vec3& albedo, const glm::vec3& N, const glm::vec3& V,
                                     const glm::vec3& L)
    {
        constexpr f32 kEpsilon = 0.0001f;
        constexpr f32 kPi = 3.14159265359f;
        const f32 roughness = 1.0f;
        const f32 metallic = 0.0f;

        const glm::vec3 H = glm::normalize(V + L);
        const f32 a = roughness * roughness;
        const f32 a2 = a * a;
        const f32 NdotH = std::max(glm::dot(N, H), 0.0f);
        f32 denom = NdotH * NdotH * (a2 - 1.0f) + 1.0f;
        denom = kPi * denom * denom;
        const f32 ndf = a2 / std::max(denom, kEpsilon);

        const auto schlickGGX = [&](f32 NdotX)
        {
            const f32 r = roughness + 1.0f;
            const f32 k = (r * r) / 8.0f;
            return NdotX / std::max(NdotX * (1.0f - k) + k, kEpsilon);
        };
        const f32 NdotV = std::max(glm::dot(N, V), 0.0f);
        const f32 NdotL = std::max(glm::dot(N, L), 0.0f);
        const f32 g = schlickGGX(NdotV) * schlickGGX(NdotL);

        const glm::vec3 f0(0.04f);
        const f32 hDotV = std::max(glm::dot(H, V), 0.0f);
        const glm::vec3 fresnel = f0 + (glm::vec3(1.0f) - f0) * std::pow(1.0f - hDotV, 5.0f);

        const glm::vec3 specular = (ndf * g * fresnel) / (4.0f * NdotV * NdotL + kEpsilon);
        const glm::vec3 kD = (glm::vec3(1.0f) - fresnel) * (1.0f - metallic);
        const glm::vec3 brdf = kD * albedo * (1.0f / kPi) + specular;

        const glm::vec3 lo = brdf * NdotL;                   // white light, intensity 1, no attenuation
        const glm::vec3 ambient = glm::vec3(0.03f) * albedo; // calculateSimpleAmbient, ao = 1
        return ambient + lo;
    }
} // namespace

// =============================================================================
// DeferredLighting (#691): the G-buffer sampling tenant.
//
// Imports 5 G-buffer stand-ins under the pass's blackboard names, runs the
// UNMODIFIED pass against a caller-backed {RGBA8, R32I, D24S8} scene FB and
// a real (cleared) GBuffer object, and pins:
//   * the far band (depth 1.0): the emissive/sky passthrough EXACT;
//   * the lit band: a single pixel's full Lambert+GGX term from the known
//     G-buffer normal/albedo against one directional light, mirrored on the
//     CPU (MirrorDeferredLitPixel) — light straight down the normal;
//   * SetFramebufferDrawAttachments narrowing: the lighting draw touches
//     only RT0 while the {1}-narrowed COLOR blit lands the G-buffer's
//     entity-ID clear (42) in RT1 — the blit-remap half of the mechanism;
//   * the two shadow-sampler families bind without validation errors
//     (compare-on placeholders via NullSamplerKind::Texture2DArrayShadow,
//     compare-off raw views via CreateDepthArrayCompareOffViewHandle);
//   * the depth blit (G-buffer -> scene) rides the same BlitFramebuffer
//     path the OITPrepare tenant pinned by content.
// =============================================================================
TEST_F(VulkanPassSuite, DeferredLightingShadesAKnownGBufferAndBlitsEntityIds)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());

    // The ambient path keys off PROCESS-GLOBAL state: the light-probe
    // setting AND the global IBL handles (earlier GL suites leave real
    // GL-currency IBL maps published, flipping iblAvailable on — the maps
    // then resolve to Vulkan nulls and the ambient term silently swaps from
    // simple-ambient to sampled-black, a -6/255 red shift the lit-band
    // contract caught in the full-suite run). Force the deterministic
    // simple-ambient configuration and restore on exit.
    auto& settings = Renderer3D::GetRendererSettings();
    const bool prevProbes = settings.Deferred.EnableLightProbes;
    settings.Deferred.EnableLightProbes = false;
    const RHI::ResourceHandle prevIrradiance = Renderer3D::GetGlobalIrradianceMapHandle();
    const RHI::ResourceHandle prevPrefilter = Renderer3D::GetGlobalPrefilterMapHandle();
    const RHI::ResourceHandle prevBrdfLut = Renderer3D::GetGlobalBRDFLutMapHandle();
    const RHI::ResourceHandle prevEnvironment = Renderer3D::GetGlobalEnvironmentMapHandle();
    const f32 prevIblIntensity = Renderer3D::GetGlobalIBLIntensity();
    Renderer3D::ClearGlobalIBL();

    // --- G-buffer stand-ins --------------------------------------------------
    // Albedo (0.8, 0.2, 0.2), metallic 0. Normal +Z oct-encodes to (0,0);
    // roughness 1, ao 1. Emissive: sky colour in the far band, 0 in the lit
    // band (the shader adds it). Depth: far band 1.0, lit band 128/255.
    auto albedoTexture = MakeSolidTexture(kSize, 204, 51, 51, 0);
    auto normalTexture = MakeSolidTexture(kSize, 0, 0, 255, 255);
    auto emissiveTexture = MakeHorizontalSplitTexture(kSize, 64, { 30, 60, 200, 0 }, { 0, 0, 0, 0 });
    auto velocityTexture = MakeSolidTexture(kSize, 0, 0, 0, 0);
    auto depthTexture = MakeHorizontalSplitTexture(kSize, 64, { 255, 0, 0, 255 }, { 128, 0, 0, 255 });
    ASSERT_TRUE(albedoTexture && normalTexture && emissiveTexture && velocityTexture && depthTexture);

    // --- UBOs the shader declares (bind them ALL — the DRS lesson) ----------
    // Camera: eye at +10 Z looking down -Z. World positions come from the
    // MotionBlur block's identity inverse-VP, so the lit-band pixel at the
    // band centre sits near the origin and V ~ N ~ L.
    ShaderBindingLayout::CameraUBO cameraData{};
    cameraData.ViewProjection = glm::mat4(1.0f);
    cameraData.View = glm::mat4(1.0f);
    cameraData.Projection = glm::mat4(1.0f);
    cameraData.Position = glm::vec3(0.0f, 0.0f, 10.0f);
    cameraData.PrevViewProjection = glm::mat4(1.0f);
    cameraData.RenderOrigin = glm::vec3(0.0f);
    auto cameraUbo = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());

    // One directional light along -Z (L = +Z = the G-buffer normal), white,
    // intensity 1, no shadow entry (direction.w = -1).
    auto lightData = std::make_unique<ShaderBindingLayout::MultiLightUBO>();
    std::memset(lightData.get(), 0, sizeof(ShaderBindingLayout::MultiLightUBO));
    lightData->LightCount = 1;
    lightData->MaxLights = static_cast<i32>(ShaderBindingLayout::MultiLightUBO::MAX_LIGHTS);
    lightData->DirectionalLightCount = 1;
    lightData->Lights[0].Position = glm::vec4(0.0f, 0.0f, 0.0f, 0.0f); // w = 0: DIRECTIONAL_LIGHT
    lightData->Lights[0].Direction = glm::vec4(0.0f, 0.0f, -1.0f, -1.0f);
    lightData->Lights[0].Color = glm::vec4(1.0f, 1.0f, 1.0f, 1.0f);
    lightData->Lights[0].SpotParams = glm::vec4(0.0f, 0.0f, 0.0f, 0.0f);
    auto lightsUbo = UniformBuffer::Create(ShaderBindingLayout::MultiLightUBO::GetSize(),
                                           ShaderBindingLayout::UBO_MULTI_LIGHTS);
    lightsUbo->SetData(lightData.get(), ShaderBindingLayout::MultiLightUBO::GetSize());

    // Shadows fully disabled (DirectionalShadowEnabled = 0, no atlas entries).
    auto shadowData = std::make_unique<ShaderBindingLayout::ShadowUBO>();
    std::memset(shadowData.get(), 0, sizeof(ShaderBindingLayout::ShadowUBO));
    auto shadowUbo = UniformBuffer::Create(ShaderBindingLayout::ShadowUBO::GetSize(), ShaderBindingLayout::UBO_SHADOW);
    shadowUbo->SetData(shadowData.get(), ShaderBindingLayout::ShadowUBO::GetSize());

    // MotionBlur block: identity inverse-VP -> worldPos = (uv*2-1, d*2-1).
    MotionBlurUBOData mbData{};
    mbData.InverseViewProjection = glm::mat4(1.0f);
    mbData.PrevViewProjection = glm::mat4(1.0f);
    auto mbUbo = UniformBuffer::Create(sizeof(MotionBlurUBOData), 8);
    mbUbo->SetData(&mbData, sizeof(MotionBlurUBOData));

    // Atmosphere shading (UBO 54): zeros = wetness off, cloud shadow 1.0.
    struct AtmosphereShadingZeros
    {
        glm::vec4 Params0{ 0.0f };
        glm::vec4 Params1{ 0.0f };
    } atmosphereZeros;
    // The buffer is the size of the whole block the shader declares, zeros
    // past the two members above: a shorter one is refused by the uniform
    // block contract (issue #1330) and logged as an error.
    std::vector<u8> atmosphereBlock(UBOStructures::AtmosphereShadingUBO::GetSize(), u8{ 0 });
    std::memcpy(atmosphereBlock.data(), &atmosphereZeros, sizeof(atmosphereZeros));
    auto atmosphereUbo = UniformBuffer::Create(static_cast<u32>(atmosphereBlock.size()),
                                               ShaderBindingLayout::UBO_ATMOSPHERE_SHADING);
    atmosphereUbo->SetData(atmosphereBlock.data(), static_cast<u32>(atmosphereBlock.size()));

    // Forward+ params (UBO 25): zeros = fplusActive false (the production
    // "disabled UBO" shape).
    struct ForwardPlusZeros
    {
        glm::uvec4 Params{ 0u };
        glm::vec4 Depth{ 0.0f };
    } fplusZeros;
    std::vector<u8> fplusBlock(UBOStructures::ForwardPlusUBO::GetSize(), u8{ 0 });
    std::memcpy(fplusBlock.data(), &fplusZeros, sizeof(fplusZeros));
    auto fplusUbo = UniformBuffer::Create(static_cast<u32>(fplusBlock.size()), ShaderBindingLayout::UBO_FORWARD_PLUS);
    fplusUbo->SetData(fplusBlock.data(), static_cast<u32>(fplusBlock.size()));

    // --- the pass + its objects ---------------------------------------------
    // Real single-sample GBuffer: dimensions + the blit SOURCE. Its cleared
    // depth (1.0) and entity attachment (42) are what the two blits hand to
    // the scene FB.
    auto gbuffer = GBuffer::Create(kSize, kSize, 1);
    ASSERT_TRUE(gbuffer);
    // Copy the Ref: the accessor returns a const Ref, which const-propagates
    // to the framebuffer, and the clear is a mutating call. The clear itself
    // runs INSIDE SubmitFrame below — the facade transfer clears need the
    // recording bracket (outside it they are counted stubs and no-op).
    Ref<Framebuffer> gbufferSamplingFB = gbuffer->GetSamplingFramebuffer();

    FramebufferSpecification sceneSpec;
    sceneSpec.Width = kSize;
    sceneSpec.Height = kSize;
    sceneSpec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::RED_INTEGER,
                              FramebufferTextureFormat::Depth };
    Ref<Framebuffer> sceneFramebuffer = Framebuffer::Create(sceneSpec);
    ASSERT_TRUE(sceneFramebuffer);

    auto deferredLighting = Ref<DeferredLightingPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    deferredLighting->Init(initSpec);
    deferredLighting->SetGBuffer(gbuffer);
    deferredLighting->SetPerSampleLighting(false);

    RenderGraph graph;
    graph.SetTransientMaterializationEnabled(true);
    auto& blackboard = graph.GetBlackboard();

    RGResourceDesc sceneDesc;
    sceneDesc.Kind = RGResourceHandle::Kind::Framebuffer;
    sceneDesc.Format = RGResourceFormat::RGBA8UNorm;
    sceneDesc.Width = kSize;
    sceneDesc.Height = kSize;
    blackboard.Scene.SceneColor =
        graph.DeclareTransientFramebuffer(ResourceNames::SceneColor, sceneDesc, sceneFramebuffer);

    RGResourceDesc importDesc;
    importDesc.Kind = RGResourceHandle::Kind::Texture2D;
    importDesc.Format = RGResourceFormat::RGBA8UNorm;
    importDesc.Width = kSize;
    importDesc.Height = kSize;
    blackboard.GBuffer.GBufferAlbedo =
        graph.ImportTextureHandle(ResourceNames::GBufferAlbedo, albedoTexture->GetRHIHandle(), importDesc);
    blackboard.GBuffer.GBufferNormal =
        graph.ImportTextureHandle(ResourceNames::GBufferNormal, normalTexture->GetRHIHandle(), importDesc);
    blackboard.GBuffer.GBufferEmissive =
        graph.ImportTextureHandle(ResourceNames::GBufferEmissive, emissiveTexture->GetRHIHandle(), importDesc);
    blackboard.GBuffer.Velocity =
        graph.ImportTextureHandle(ResourceNames::Velocity, velocityTexture->GetRHIHandle(), importDesc);
    blackboard.Scene.SceneDepth =
        graph.ImportTextureHandle(ResourceNames::SceneDepth, depthTexture->GetRHIHandle(), importDesc);

    graph.AddNode(deferredLighting);
    graph.SetFinalPass("DeferredLightingPass");
    graph.BuildFrameGraph();

    // The shadow placeholder arrays (compare-on family) + their raw aliases
    // (compare-off family, via CreateDepthArrayCompareOffViewHandle) bind
    // during Execute. Materialise them eagerly and pre-transition out of
    // UNDEFINED to the sampled layout their descriptors bake — the fog
    // tenant's placeholder recipe (their content is never read: shadows are
    // disabled in the Shadow UBO).
    const RHI::ResourceHandle csmPlaceholder = ShadowMap::GetCSMPlaceholderHandle();
    const RHI::ResourceHandle atlasPlaceholder = ShadowMap::GetAtlasPlaceholderHandle();
    const RHI::ResourceHandle csmRawAlias = ShadowMap::GetCSMRawPlaceholderHandle();
    ASSERT_TRUE(csmPlaceholder.IsValid());
    ASSERT_TRUE(atlasPlaceholder.IsValid());
    ASSERT_TRUE(csmRawAlias.IsValid())
        << "CreateDepthArrayCompareOffViewHandle must mint the raw alias on Vulkan";

    SubmitFrame(
        [&]()
        {
            // THE PRODUCTION PRECONDITION, and the whole reason this tenant
            // exists in this shape (issue #1002). A real deferred frame reaches
            // DeferredLightingPass straight out of the G-buffer geometry pass,
            // so BACK-FACE CULLING IS ENABLED when the fullscreen lighting
            // triangle is drawn. This test used to run with the recorded
            // default (culling off), where the pass's own cull state is inert —
            // and that one substitution hid the bug completely: the pass set
            // the cull FACE without disabling culling, and on Vulkan the
            // NDC-passthrough triangle is BACK-facing (it skips the projection
            // seam's clip-y negation that FlushDynamicState's no-swap winding
            // rule is composed against), so the entire lighting draw was culled
            // and SceneColor kept its clear colour. Recording the enable here
            // is what makes the lit-band assertions below fail if anything ever
            // face-culls this draw again.
            RenderCommand::EnableCulling();
            RenderCommand::SetCullFace(RHI::CullMode::Back);
            RenderCommand::SetFrontFace(RHI::FrontFace::CounterClockwise);

            // Author the G-buffer content the pass's blits copy: entity RT4
            // -> 42, depth -> 1.0 (float RTs -> 0, unread here).
            gbufferSamplingFB->ClearAllAttachments(glm::vec4(0.0f), 42);
            for (const RHI::ResourceHandle handle : { csmPlaceholder, atlasPlaceholder })
            {
                RHI::Barrier toSampled{};
                toSampled.Resource = handle;
                toSampled.Before = RHI::Access::Undefined;
                toSampled.After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
            }
            graph.Execute();
            // Put the recorded default back: this state is PROCESS-global, so a
            // later tenant that never states an opinion would otherwise inherit
            // the enable recorded above.
            RenderCommand::DisableCulling();

            RHI::Barrier toSampled{};
            toSampled.Resource = sceneFramebuffer->GetColorAttachmentHandle(0);
            // The chain ends in the two transfer blits (depth + entity id),
            // but RT0's last access is the lighting draw's attachment write.
            toSampled.Before = RHI::Access::ColorAttachmentWrite;
            toSampled.After = RHI::Access::ShaderSampleRead;
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });

            RHI::Barrier entityToSampled{};
            entityToSampled.Resource = sceneFramebuffer->GetColorAttachmentHandle(1);
            entityToSampled.Before = RHI::Access::TransferWrite; // the entity-ID blit
            entityToSampled.After = RHI::Access::ShaderSampleRead;
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &entityToSampled, 1 });
        });

    EXPECT_TRUE(deferredLighting->GetTarget()) << "the pass early-returned";
    for (const auto& failure : graph.GetResolveFailures())
    {
        ADD_FAILURE() << "DeferredLighting resolve failure: pass='" << failure.PassName.ToView() << "' reason='"
                      << failure.Reason.ToView() << "' x" << failure.Count;
    }
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);

    TArray64<u8> rendered;
    auto* vkScene = static_cast<VulkanFramebuffer*>(sceneFramebuffer.Raw());
    ASSERT_TRUE(vkScene->GetColorAttachmentImage(0)->GetData(rendered, 0));
    ASSERT_EQ(rendered.Num(), static_cast<sizet>(kSize) * kSize * 4);

    const auto px = [&](u32 x, u32 y)
    {
        const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
        return std::array<int, 3>{ rendered[i], rendered[i + 1], rendered[i + 2] };
    };

    // Far band (depth 1.0): the emissive passthrough, EXACT.
    const auto sky = px(64, 32);
    EXPECT_EQ(sky[0], 30) << "far-plane pixels must pass the emissive stand-in through";
    EXPECT_EQ(sky[1], 60);
    EXPECT_EQ(sky[2], 200);

    // Lit band: mirror the shader term-for-term at the probe pixel. World
    // position from the identity inverse-VP at uv=(64.5,96.5)/128, GL-shaped
    // depth 128/255; the light comes straight down the normal.
    {
        const glm::vec2 uv((64.0f + 0.5f) / kSize, (96.0f + 0.5f) / kSize);
        const f32 depth = 128.0f / 255.0f;
        const glm::vec3 worldPos(uv.x * 2.0f - 1.0f, uv.y * 2.0f - 1.0f, depth * 2.0f - 1.0f);
        const glm::vec3 albedo(204.0f / 255.0f, 51.0f / 255.0f, 51.0f / 255.0f);
        const glm::vec3 N(0.0f, 0.0f, 1.0f);
        const glm::vec3 V = glm::normalize(cameraData.Position - worldPos);
        const glm::vec3 L(0.0f, 0.0f, 1.0f);
        const glm::vec3 expected = MirrorDeferredLitPixel(albedo, N, V, L);

        const auto lit = px(64, 96);
        EXPECT_NEAR(lit[0], static_cast<int>(std::lround(std::clamp(expected.r, 0.0f, 1.0f) * 255.0f)), 4)
            << "lit-band red: ambient(0.03) + Lambert + GGX at N=L";
        EXPECT_NEAR(lit[1], static_cast<int>(std::lround(std::clamp(expected.g, 0.0f, 1.0f) * 255.0f)), 4);
        EXPECT_NEAR(lit[2], static_cast<int>(std::lround(std::clamp(expected.b, 0.0f, 1.0f) * 255.0f)), 4);
    }

    // The {1}-narrowed entity blit: RT1 carries the G-buffer's 42 clear
    // everywhere — and RT0 visibly does NOT (the narrow remapped the copy).
    TArray64<u8> entityBytes;
    ASSERT_TRUE(vkScene->GetColorAttachmentImage(1)->GetData(entityBytes, 0));
    ASSERT_EQ(entityBytes.Num(), static_cast<sizet>(kSize) * kSize * 4);
    const auto* entityIds = reinterpret_cast<const i32*>(entityBytes.GetData());
    for (const auto& [x, y] : { std::pair<u32, u32>{ 0, 0 }, { 64, 64 }, { 127, 127 } })
    {
        EXPECT_EQ(entityIds[static_cast<sizet>(y) * kSize + x], 42)
            << "the narrowed colour blit must land the G-buffer entity clear in RT1 at (" << x << "," << y << ")";
    }

    // The pass lazily created the CSM/atlas placeholder array — a
    // process-static Ref that must die before this device tears down (the
    // fog tenant's discipline).
    vkDeviceWaitIdle(m_Device->GetDevice());
    ShadowMap::ShutdownPlaceholders();
    settings.Deferred.EnableLightProbes = prevProbes;
    Renderer3D::SetGlobalIBL(prevIrradiance, prevPrefilter, prevBrdfLut, prevEnvironment, prevIblIntensity);
}

namespace
{
    // The registry's 32-byte MDI command record (DrawElementsIndirectCommand +
    // 12 pad bytes — VkDrawIndexedIndirectCommand is the same 5-field prefix).
    // ONE spelling shared by both VirtualGeometry tenants below, so a stride or
    // field-order change cannot desynchronize them.
    struct VgMdiCommand
    {
        u32 IndexCount = 0;
        u32 InstanceCount = 0;
        u32 FirstIndex = 0;
        i32 BaseVertex = 0;
        u32 BaseInstance = 0;
        u32 Pad[3] = { 0, 0, 0 };
    };
    static_assert(sizeof(VgMdiCommand) == 32, "the registry's MDI stride is 32 bytes");

    // The heap lanes of a material with no maps, as CommandDispatch writes them:
    // the null texture in every one. A zeroed lane names a descriptor of the
    // driver's own, and the backend refuses the draw (#2108).
    void WriteNullMaterialLanes(ShaderBindingLayout::PBRMaterialUBO& material)
    {
        const RHI::HeapOffset null = HeapBinding::ResolveShaderHeapNullTexture();
        ASSERT_TRUE(null.IsValid());
        material.HeapOffsets[0] = glm::uvec4(null.Value);
        material.HeapOffsets[1].x = null.Value;
    }
} // namespace

// =============================================================================
// VirtualGeometry (#691): the MDI-count indirect-draw entry.
//
// BLOCKER LIST, RE-CHECKED AGAINST THE CODE (issue #1107). This comment used to
// give three reasons the FULL VirtualGeometryPass stays out, and a stale
// blocker list is what kept the gap open for a release cycle — so it is now
// written as what is true today, with the two that expired named as expired:
//
//   * EXPIRED — "the cull/raster compute shaders drive ~15 bare uniforms
//     through ComputeShader::Set* (no-ops on the SPIR-V route)". Issue #691
//     migrated them: VirtualClusterCull.comp reads the std140
//     VirtualClusterCullParams block at binding 69 and VirtualClusterRaster.comp
//     the VirtualRasterParams block at 70, with C++ twins
//     UBOStructures::VirtualClusterCullUBO / VirtualRasterUBO.
//     MigratedComputeShadersCompileOnVulkan proves both compile here, and
//     VirtualGeometrySoftwareRasterMatchesTheGLReference below now DRIVES the
//     raster through those blocks on the device.
//   * EXPIRED for a hand-authored tenant — "the material loop rides
//     CommandDispatch::UploadMaterialForDirectDraw". That call only forwards a
//     PODMaterialData into the shared material UBO; a tenant that fills
//     ShaderBindingLayout::PBRMaterialUBO itself reaches the same shader state,
//     which THIS tenant already does below. It remains a blocker for driving
//     VirtualGeometryPass::Execute unmodified, because that reads its materials
//     out of FrameDataBufferManager, which is Renderer3D-owned GL currency here
//     (the same reason SceneRenderPass's opaque bucket stays out — see its
//     tenant's note).
//   * STILL REAL — VirtualMeshRegistry seeding needs cooked VirtualMeshAssets
//     (the VirtualMeshBuilder cook, not reachable from a plain run). Both
//     virtual-geometry tenants here therefore hand-author a cluster set in the
//     pooled shape the registry produces, which is what the issue suggested and
//     is enough for everything below.
//
// So this tenant pins the INDIRECT-DRAW ENTRY itself — with the REAL VirtualMeshGBuffer.glsl and a
// hand-authored cluster set, which is strictly stronger than a V1 stand-in:
//
//   * vkCmdDrawIndexedIndirectCount from a hand-built 2-command buffer
//     (32-byte stride pass-through: command 1 reads wrong bytes if the stride
//     is dropped) + a VirtualDrawArgs count buffer;
//   * THE COUNT BUFFER DRIVES: chain 2 rewrites DrawCount 2 -> 1 with
//     maxDrawCount still 2, and the second cluster must vanish;
//   * per-command FirstIndex/BaseVertex land each cluster on its pooled slot
//     (the registry's segmentation contract);
//   * the SPIR-V DrawParameters capability: the shader requires
//     GL_ARB_shader_draw_parameters (gl_BaseInstanceARB -> v_DbgSlot), so
//     shaderc must emit the capability and the device must enable
//     shaderDrawParameters — module/pipeline creation fails validation
//     otherwise, and this suite's zero-error gate catches it;
//   * TextureBarrier() — the pass's phase-2 "draw depth, then sample it"
//     fence — lowers to scope-end + a conservative global barrier.
//
// The shader's debug SSBOs (33/38) and UBO 50 are bound with zeroed stand-ins
// (mode 0 = off); its VirtualDebugViz storage images (image units 0/1) stay
// unbound — never accessed under mode 0, the "content-safe, heap
// descriptors invisible to validation" precedent (no R32UI ImageFormat exists
// to stage a real one).
// =============================================================================
TEST_F(VulkanPassSuite, VirtualGeometryMdiCountDrawsHandAuthoredClusters)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();
    const u64 unfedBefore = api.GetUnfedStorageBindingCount();

    // --- the real MDI shader (DrawParameters capability gate) ---------------
    auto vgShader = Shader::Create("assets/shaders/VirtualMeshGBuffer.glsl");
    ASSERT_TRUE(vgShader);
    ASSERT_EQ(vgShader->GetCompilationStatus(), ShaderCompilationStatus::Ready)
        << "VirtualMeshGBuffer.glsl must compile through shaderc (GL_ARB_shader_draw_parameters)";

    // --- hand-authored cluster set ------------------------------------------
    // Two 4-vertex quad clusters in the pooled-array shape: cluster 0 on the
    // left (NDC x -0.9..-0.1), cluster 1 on the right (0.1..0.9), both
    // y -0.4..0.4 at z 0.5. Identity camera => authored NDC.
    std::array<VirtualGpuVertex, 8> vertices{};
    const auto quad = [&](sizet base, f32 x0, f32 x1)
    {
        vertices[base + 0].PositionU = { x0, -0.4f, 0.5f, 0.0f };
        vertices[base + 1].PositionU = { x1, -0.4f, 0.5f, 1.0f };
        vertices[base + 2].PositionU = { x1, 0.4f, 0.5f, 1.0f };
        vertices[base + 3].PositionU = { x0, 0.4f, 0.5f, 0.0f };
        for (sizet i = 0; i < 4; ++i)
            vertices[base + i].NormalV = { 0.0f, 0.0f, 1.0f, 0.0f };
    };
    quad(0, -0.9f, -0.1f);
    quad(4, 0.1f, 0.9f);
    auto vertexSSBO = StorageBuffer::Create(static_cast<u32>(vertices.size() * sizeof(VirtualGpuVertex)),
                                            ShaderBindingLayout::SSBO_VIRTUAL_VERTICES);
    vertexSSBO->SetData(vertices.data(), static_cast<u32>(vertices.size() * sizeof(VirtualGpuVertex)));
    vertexSSBO->Bind();

    VirtualInstanceGpuRecord instance{};
    instance.EntityID = 7;
    auto instanceSSBO = StorageBuffer::Create(sizeof(VirtualInstanceGpuRecord),
                                              ShaderBindingLayout::SSBO_VIRTUAL_INSTANCES);
    instanceSSBO->SetData(&instance, sizeof(instance));
    instanceSSBO->Bind();

    // Debug stand-ins (read only under debug mode != 0, but the root layout
    // wants live addresses): one zeroed cluster record + two visible records.
    VirtualClusterGpuRecord zeroCluster{};
    auto dbgClusterSSBO = StorageBuffer::Create(sizeof(VirtualClusterGpuRecord),
                                                ShaderBindingLayout::SSBO_VIRTUAL_CLUSTERS);
    dbgClusterSSBO->SetData(&zeroCluster, sizeof(zeroCluster));
    dbgClusterSSBO->Bind();
    std::array<VirtualVisibleCluster, 2> zeroVisible{};
    auto dbgVisibleSSBO = StorageBuffer::Create(sizeof(zeroVisible), ShaderBindingLayout::SSBO_VIRTUAL_VISIBLE);
    dbgVisibleSSBO->SetData(zeroVisible.data(), sizeof(zeroVisible));
    dbgVisibleSSBO->Bind();

    // Pooled cluster-local index buffer: each cluster's 6 indices are LOCAL
    // (0..3); the command's BaseVertex lands them on the pooled slot.
    //
    // BUILT THE WAY THE REGISTRY BUILDS IT (issue #1052), which is the whole
    // point of this block. It used to read
    //
    //     auto indexBuffer = IndexBuffer::Create(indices, 12);   // object-backed
    //     auto vao = VertexArray::Create();
    //     vao->SetIndexBuffer(indexBuffer);
    //
    // and that substitution is what let virtual geometry ship broken on Vulkan
    // twice. VirtualMeshRegistry mints a RAW handle
    // (RenderCommand::CreateBufferHandle), fills it through the upload path,
    // hangs it on a raw VAO with SetVertexArrayIndexBuffer, AND binds the same
    // handle a second way as SSBO_VIRTUAL_INDICES — four production seams the
    // object-backed spelling shares nothing with. An object-backed
    // VulkanIndexBuffer already carried every usage bit and registry entry the
    // draw needed; the raw one carried none of them, and the test could not
    // fail because the buffer it exercised was not the buffer that breaks.
    // See substituted-seams-compound.md.
    u32 indices[] = { 0u, 1u, 2u, 2u, 3u, 0u, 0u, 1u, 2u, 2u, 3u, 0u };
    const RHI::ResourceHandle indexArena = RenderCommand::CreateBufferHandle();
    ASSERT_TRUE(indexArena.IsValid());
    RenderCommand::AllocateBufferStorage(indexArena, sizeof(indices), RHI::MemoryResidency::DeviceLocal);
    RenderCommand::UploadBufferSubData(indexArena, 0, sizeof(indices), indices);
    const RHI::ResourceHandle rawVao = RenderCommand::CreateVertexArrayHandle();
    ASSERT_TRUE(rawVao.IsValid());
    RenderCommand::SetVertexArrayIndexBuffer(rawVao, indexArena);
    // The second role. The registry's arena is "element-buffer + SSBO_
    // VIRTUAL_INDICES arena", and binding 42 is where every VG shader reads the
    // cluster-local indices — the binding that had no published occupant and
    // lost the device in #1054. This tenant never bound it at all.
    RenderCommand::BindStorageBuffer(ShaderBindingLayout::SSBO_VIRTUAL_INDICES, indexArena);

    std::array<VgMdiCommand, 2> commands{};
    commands[0] = { 6u, 1u, 0u, 0, 0u, {} };
    commands[1] = { 6u, 1u, 6u, 4, 1u, {} }; // BaseInstance 1 -> v_DbgSlot record 1
    auto commandSSBO = StorageBuffer::Create(sizeof(commands), ShaderBindingLayout::SSBO_VIRTUAL_DRAW_COMMANDS);
    commandSSBO->SetData(commands.data(), sizeof(commands));
    commandSSBO->Bind();

    VirtualDrawArgs args{};
    args.DrawCount = 2;
    auto argsSSBO = StorageBuffer::Create(sizeof(VirtualDrawArgs), ShaderBindingLayout::SSBO_VIRTUAL_DRAW_ARGS);
    argsSSBO->SetData(&args, sizeof(args));
    argsSSBO->Bind();

    // --- every UBO the shader declares (the DRS lesson) ---------------------
    ShaderBindingLayout::CameraUBO cameraData{};
    cameraData.ViewProjection = glm::mat4(1.0f);
    cameraData.View = glm::mat4(1.0f);
    cameraData.Projection = glm::mat4(1.0f);
    cameraData.Position = glm::vec3(0.0f, 0.0f, 1.0f);
    cameraData.PrevViewProjection = glm::mat4(1.0f);
    auto cameraUbo = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());

    MotionBlurUBOData mbData{};
    mbData.InverseViewProjection = glm::mat4(1.0f);
    mbData.PrevViewProjection = glm::mat4(1.0f);
    auto mbUbo = UniformBuffer::Create(sizeof(MotionBlurUBOData), 8);
    mbUbo->SetData(&mbData, sizeof(mbData));

    ShaderBindingLayout::PBRMaterialUBO material{};
    ASSERT_NO_FATAL_FAILURE(WriteNullMaterialLanes(material));
    material.BaseColorFactor = glm::vec4(0.8f, 0.2f, 0.1f, 1.0f);
    material.EmissiveFactor = glm::vec4(0.0f);
    material.MetallicFactor = 0.0f;
    material.RoughnessFactor = 1.0f;
    material.NormalScale = 1.0f;
    material.OcclusionStrength = 1.0f;
    material.UseAlbedoMap = 0;
    material.UseNormalMap = 0;
    material.UseMetallicRoughnessMap = 0;
    material.UseAOMap = 0;
    material.UseEmissiveMap = 0;
    material.ApplyGammaCorrection = 0;
    material.EnableLightProbes = 0;
    auto materialUbo = UniformBuffer::Create(sizeof(ShaderBindingLayout::PBRMaterialUBO),
                                             ShaderBindingLayout::UBO_MATERIAL);
    materialUbo->SetData(&material, sizeof(material));

    VirtualDrawInfoGpu drawInfo{}; // instance 0, segment base 0
    auto drawInfoUbo = UniformBuffer::Create(sizeof(VirtualDrawInfoGpu), ShaderBindingLayout::UBO_VIRTUAL_DRAW);
    drawInfoUbo->SetData(&drawInfo, sizeof(drawInfo));

    const u32 debugInfo[4] = { 0u, 0u, 0u, 0u }; // debug mode OFF
    auto debugInfoUbo = UniformBuffer::Create(16, ShaderBindingLayout::UBO_VIRTUAL_DEBUG);
    debugInfoUbo->SetData(debugInfo, sizeof(debugInfo));

    auto whiteTexture = MakeSolidTexture(4, 255, 255, 255, 255);
    ASSERT_TRUE(whiteTexture);

    // --- G-Buffer-shaped MRT target -----------------------------------------
    FramebufferSpecification gbufferSpec;
    gbufferSpec.Width = kSize;
    gbufferSpec.Height = kSize;
    gbufferSpec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::RGBA16F,
                                FramebufferTextureFormat::RGBA16F, FramebufferTextureFormat::RG16F,
                                FramebufferTextureFormat::RED_INTEGER, FramebufferTextureFormat::Depth };
    Ref<Framebuffer> gbufferFB = Framebuffer::Create(gbufferSpec);
    ASSERT_TRUE(gbufferFB);

    const auto runChain = [&](u32 gpuDrawCount)
    {
        args.DrawCount = gpuDrawCount;
        argsSSBO->SetData(&args, sizeof(args));

        SubmitFrame(
            [&]()
            {
                gbufferFB->Bind();
                RenderCommand::SetViewport(0, 0, kSize, kSize);
                RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
                RenderCommand::Clear(); // folds into the first draw's loadOp (+ depth -> 1.0)
                RenderCommand::SetDepthTest(true);
                RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
                RenderCommand::SetDepthMask(true);
                RenderCommand::SetBlendState(false);
                RenderCommand::DisableCulling();

                vgShader->Bind();
                for (const u32 slot : { 0u, 1u, 2u, 4u, 5u })
                    RenderCommand::BindTexture(slot, whiteTexture->GetRHIHandle());

                // maxDrawCount stays 2 in BOTH chains: the count BUFFER must
                // drive (chain 2's contract).
                RenderCommand::MultiDrawElementsIndirectCountRaw(
                    rawVao, commandSSBO->GetRHIHandle(), 0u,
                    argsSSBO->GetRHIHandle(), 0u, 2u, 32u);

                // The pass's phase-2 fence: framebuffer writes -> texture
                // fetches. Scope-end + conservative global barrier.
                RenderCommand::TextureBarrier();

                for (const u32 attachment : { 0u, 4u })
                {
                    RHI::Barrier toSampled{};
                    toSampled.Resource = gbufferFB->GetColorAttachmentHandle(attachment);
                    toSampled.Before = RHI::Access::ColorAttachmentWrite;
                    toSampled.After = RHI::Access::ShaderSampleRead;
                    api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
                }
            });

        EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 1u) << "the one MDI-count draw";
        EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);
    };

    auto* vkGbuffer = static_cast<VulkanFramebuffer*>(gbufferFB.Raw());
    const auto albedoAt = [&](const TArray64<u8>& rgba, u32 x, u32 y)
    {
        const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
        return std::array<int, 3>{ rgba[i], rgba[i + 1], rgba[i + 2] };
    };

    // --- chain 1: count = 2 -> both clusters land ---------------------------
    runChain(2u);
    {
        TArray64<u8> albedo;
        TArray64<u8> entityBytes;
        ASSERT_TRUE(vkGbuffer->GetColorAttachmentImage(0)->GetData(albedo, 0));
        ASSERT_TRUE(vkGbuffer->GetColorAttachmentImage(4)->GetData(entityBytes, 0));
        const auto* entities = reinterpret_cast<const i32*>(entityBytes.GetData());

        const auto left = albedoAt(albedo, 32, 64);
        EXPECT_NEAR(left[0], 204, 3) << "cluster 0 albedo (command 0: FirstIndex 0, BaseVertex 0)";
        EXPECT_NEAR(left[1], 51, 3);
        EXPECT_NEAR(left[2], 26, 3);
        const auto right = albedoAt(albedo, 96, 64);
        EXPECT_NEAR(right[0], 204, 3) << "cluster 1 albedo (command 1 via the 32-byte stride)";
        EXPECT_NEAR(right[1], 51, 3);
        EXPECT_NEAR(right[2], 26, 3);
        const auto background = albedoAt(albedo, 64, 5);
        EXPECT_EQ(background[0], 0) << "uncovered pixels keep the clear";

        EXPECT_EQ(entities[static_cast<sizet>(64) * kSize + 32], 7) << "cluster 0 entity id";
        EXPECT_EQ(entities[static_cast<sizet>(64) * kSize + 96], 7) << "cluster 1 entity id";
        EXPECT_EQ(entities[static_cast<sizet>(5) * kSize + 64], 0) << "uncovered entity id keeps the clear";
    }

    // --- chain 2: count = 1 (maxDrawCount still 2) -> cluster 1 vanishes ----
    runChain(1u);
    {
        TArray64<u8> albedo;
        ASSERT_TRUE(vkGbuffer->GetColorAttachmentImage(0)->GetData(albedo, 0));
        const auto left = albedoAt(albedo, 32, 64);
        EXPECT_NEAR(left[0], 204, 3) << "cluster 0 must survive the count cut";
        const auto right = albedoAt(albedo, 96, 64);
        EXPECT_EQ(right[0], 0) << "the COUNT BUFFER (not maxDrawCount) must bound the draw";
        EXPECT_EQ(right[1], 0);
        EXPECT_EQ(right[2], 0);
    }

    // The assertion that would have caught #1052 on day one, now that the
    // buffers under it are the production ones: not a single entry point this
    // frame touched fell through to a #691 no-op. It is backend-shaped rather
    // than feature-shaped — it catches the NEXT unlowered path too.
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore)
        << "MDI-count + TextureBarrier + the raw index arena's create/upload/bind must ride real "
           "implementations, not stubs";
    // ... and nothing was fed the frame arena's null block, which is the
    // device-loss precursor #1054 fixed and this test never watched.
    EXPECT_EQ(api.GetUnfedStorageBindingCount(), unfedBefore)
        << "a storage binding published the null block — the shader is reading a zero-filled stand-in";

    RenderCommand::BindStorageBuffer(ShaderBindingLayout::SSBO_VIRTUAL_INDICES, RHI::NullResource);
    RenderCommand::DeleteVertexArray(rawVao);
    RenderCommand::DeleteBuffer(indexArena);
}

// =============================================================================
// VirtualGeometry mesh-shader raster path (issue #813): the SAME hand-authored
// cluster set drawn through BOTH hardware raster pipelines, images compared.
//
// This is the acceptance contract at tenant level: the mesh path is an
// alternative ENCODING of the hardware cluster draw, so its image must match
// the MDI path's — pixel for pixel, since the fragment stage is the shared
// include and the geometry math is replicated expression-for-expression.
// Pinned here:
//   * task+mesh stages compile through shaderc (GL_EXT_mesh_shader) and build
//     a [task, mesh, fragment] VkPipeline (no vertex input / input assembly);
//   * the task stage reads VirtualDrawArgs.DrawCount (UBO49.z = args slot) and
//     fans out one mesh workgroup per visible cluster — count 1 with two
//     authored clusters must drop the second, exactly like the MDI parameter
//     buffer (the "COUNT drives" contract, mesh spelling);
//   * the mesh stage's visible[]-record addressing replaces gl_BaseInstanceARB
//     (UBO49.y = segment base + gl_WorkGroupID.x);
//   * the two pipelines produce the SAME image on albedo AND entity-id.
// SKIPs (not fails) where the device lacks VK_EXT_mesh_shader — same rule as
// every capability-gated tenant.
// =============================================================================
TEST_F(VulkanPassSuite, VirtualGeometryMeshTasksMatchTheMdiPath)
{
    if (!RenderCommand::SupportsMeshShaders())
    {
        GTEST_SKIP() << "VK_EXT_mesh_shader (task+mesh) not enabled on this device";
    }

    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    auto mdiShader = Shader::Create("assets/shaders/VirtualMeshGBuffer.glsl");
    ASSERT_TRUE(mdiShader);
    ASSERT_EQ(mdiShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    auto meshShader = Shader::Create("assets/shaders/VirtualMeshletGBuffer.glsl");
    ASSERT_TRUE(meshShader);
    ASSERT_EQ(meshShader->GetCompilationStatus(), ShaderCompilationStatus::Ready)
        << "VirtualMeshletGBuffer.glsl must compile through shaderc (GL_EXT_mesh_shader task+mesh)";

    // --- the same two quad clusters as the MDI tenant, plus the REAL cluster /
    // visible records the mesh path reads as geometry (the MDI tenant only
    // needed them as zeroed debug stand-ins) ---------------------------------
    std::array<VirtualGpuVertex, 8> vertices{};
    const auto quad = [&](sizet base, f32 x0, f32 x1)
    {
        vertices[base + 0].PositionU = { x0, -0.4f, 0.5f, 0.0f };
        vertices[base + 1].PositionU = { x1, -0.4f, 0.5f, 1.0f };
        vertices[base + 2].PositionU = { x1, 0.4f, 0.5f, 1.0f };
        vertices[base + 3].PositionU = { x0, 0.4f, 0.5f, 0.0f };
        for (sizet i = 0; i < 4; ++i)
            vertices[base + i].NormalV = { 0.0f, 0.0f, 1.0f, 0.0f };
    };
    quad(0, -0.9f, -0.1f);
    quad(4, 0.1f, 0.9f);
    auto vertexSSBO = StorageBuffer::Create(static_cast<u32>(vertices.size() * sizeof(VirtualGpuVertex)),
                                            ShaderBindingLayout::SSBO_VIRTUAL_VERTICES);
    vertexSSBO->SetData(vertices.data(), static_cast<u32>(vertices.size() * sizeof(VirtualGpuVertex)));
    vertexSSBO->Bind();

    VirtualInstanceGpuRecord instance{};
    instance.EntityID = 7;
    auto instanceSSBO = StorageBuffer::Create(sizeof(VirtualInstanceGpuRecord),
                                              ShaderBindingLayout::SSBO_VIRTUAL_INSTANCES);
    instanceSSBO->SetData(&instance, sizeof(instance));
    instanceSSBO->Bind();

    std::array<VirtualClusterGpuRecord, 2> clusters{};
    clusters[0].VertexBase = 0;
    clusters[0].IndexBase = 0;
    clusters[0].IndexCount = 6;
    clusters[0].VertexCount = 4;
    clusters[1].VertexBase = 4;
    clusters[1].IndexBase = 6;
    clusters[1].IndexCount = 6;
    clusters[1].VertexCount = 4;
    auto clusterSSBO = StorageBuffer::Create(sizeof(clusters), ShaderBindingLayout::SSBO_VIRTUAL_CLUSTERS);
    clusterSSBO->SetData(clusters.data(), sizeof(clusters));
    clusterSSBO->Bind();

    std::array<VirtualVisibleCluster, 2> visible{};
    visible[0] = { 0u, 0u, 0u, 0u };
    visible[1] = { 0u, 1u, 0u, 0u };
    auto visibleSSBO = StorageBuffer::Create(sizeof(visible), ShaderBindingLayout::SSBO_VIRTUAL_VISIBLE);
    visibleSSBO->SetData(visible.data(), sizeof(visible));
    visibleSSBO->Bind();

    // Cluster-LOCAL indices, once as the MDI element buffer and once as the
    // mesh stage's pooled index SSBO — identical values by construction.
    u32 indices[] = { 0u, 1u, 2u, 2u, 3u, 0u, 0u, 1u, 2u, 2u, 3u, 0u };
    auto indexBuffer = IndexBuffer::Create(indices, 12);
    auto vao = VertexArray::Create();
    vao->SetIndexBuffer(indexBuffer);
    auto indexSSBO = StorageBuffer::Create(sizeof(indices), ShaderBindingLayout::SSBO_VIRTUAL_INDICES);
    indexSSBO->SetData(indices, sizeof(indices));
    indexSSBO->Bind();

    std::array<VgMdiCommand, 2> commands{};
    commands[0] = { 6u, 1u, 0u, 0, 0u, {} };
    commands[1] = { 6u, 1u, 6u, 4, 1u, {} };
    auto commandSSBO = StorageBuffer::Create(sizeof(commands), ShaderBindingLayout::SSBO_VIRTUAL_DRAW_COMMANDS);
    commandSSBO->SetData(commands.data(), sizeof(commands));
    commandSSBO->Bind();

    auto argsSSBO = StorageBuffer::Create(sizeof(VirtualDrawArgs), ShaderBindingLayout::SSBO_VIRTUAL_DRAW_ARGS);
    argsSSBO->Bind();

    ShaderBindingLayout::CameraUBO cameraData{};
    cameraData.ViewProjection = glm::mat4(1.0f);
    cameraData.View = glm::mat4(1.0f);
    cameraData.Projection = glm::mat4(1.0f);
    cameraData.Position = glm::vec3(0.0f, 0.0f, 1.0f);
    cameraData.PrevViewProjection = glm::mat4(1.0f);
    auto cameraUbo = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());

    MotionBlurUBOData mbData{};
    mbData.InverseViewProjection = glm::mat4(1.0f);
    mbData.PrevViewProjection = glm::mat4(1.0f);
    auto mbUbo = UniformBuffer::Create(sizeof(MotionBlurUBOData), 8);
    mbUbo->SetData(&mbData, sizeof(mbData));

    ShaderBindingLayout::PBRMaterialUBO material{};
    ASSERT_NO_FATAL_FAILURE(WriteNullMaterialLanes(material));
    material.BaseColorFactor = glm::vec4(0.8f, 0.2f, 0.1f, 1.0f);
    material.EmissiveFactor = glm::vec4(0.0f);
    material.MetallicFactor = 0.0f;
    material.RoughnessFactor = 1.0f;
    material.NormalScale = 1.0f;
    material.OcclusionStrength = 1.0f;
    auto materialUbo = UniformBuffer::Create(sizeof(ShaderBindingLayout::PBRMaterialUBO),
                                             ShaderBindingLayout::UBO_MATERIAL);
    materialUbo->SetData(&material, sizeof(material));

    // One block serves BOTH paths: the MDI vertex stage reads InstanceIndex /
    // CommandBase, the task stage reads ArgsSlot and MaxClusters (the launch
    // clamp — the mesh twin of MDI's maxDrawCount; 0 here would clamp every
    // launch to nothing, which is what made this tenant fail once already).
    VirtualDrawInfoGpu drawInfo{};
    drawInfo.MaxClusters = 2u;
    auto drawInfoUbo = UniformBuffer::Create(sizeof(VirtualDrawInfoGpu), ShaderBindingLayout::UBO_VIRTUAL_DRAW);
    drawInfoUbo->SetData(&drawInfo, sizeof(drawInfo));

    const u32 debugInfo[4] = { 0u, 0u, 0u, 0u }; // debug mode OFF
    auto debugInfoUbo = UniformBuffer::Create(16, ShaderBindingLayout::UBO_VIRTUAL_DEBUG);
    debugInfoUbo->SetData(debugInfo, sizeof(debugInfo));

    auto whiteTexture = MakeSolidTexture(4, 255, 255, 255, 255);
    ASSERT_TRUE(whiteTexture);

    FramebufferSpecification gbufferSpec;
    gbufferSpec.Width = kSize;
    gbufferSpec.Height = kSize;
    gbufferSpec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::RGBA16F,
                                FramebufferTextureFormat::RGBA16F, FramebufferTextureFormat::RG16F,
                                FramebufferTextureFormat::RED_INTEGER, FramebufferTextureFormat::Depth };
    Ref<Framebuffer> gbufferFB = Framebuffer::Create(gbufferSpec);
    ASSERT_TRUE(gbufferFB);

    const auto runChain = [&](bool meshPath, u32 gpuDrawCount)
    {
        // Chain-local, not shared closure state: a chain that forgot to set
        // DrawCount must read as an immediately-visible zero-count blank image,
        // never inherit the previous chain's value.
        VirtualDrawArgs args{};
        args.DrawCount = gpuDrawCount;
        argsSSBO->SetData(&args, sizeof(args));

        SubmitFrame(
            [&]()
            {
                gbufferFB->Bind();
                RenderCommand::SetViewport(0, 0, kSize, kSize);
                RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
                RenderCommand::Clear();
                RenderCommand::SetDepthTest(true);
                RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
                RenderCommand::SetDepthMask(true);
                RenderCommand::SetBlendState(false);
                RenderCommand::DisableCulling();

                (meshPath ? meshShader : mdiShader)->Bind();
                for (const u32 slot : { 0u, 1u, 2u, 4u, 5u })
                    RenderCommand::BindTexture(slot, whiteTexture->GetRHIHandle());

                if (meshPath)
                {
                    // One task workgroup; it reads args[0].DrawCount and fans
                    // out that many mesh workgroups — the count never touches
                    // the CPU, same property as the MDI parameter buffer.
                    RenderCommand::DrawMeshTasks(1u, 1u, 1u);
                }
                else
                {
                    RenderCommand::MultiDrawElementsIndirectCountRaw(
                        vao->GetRHIHandle(), commandSSBO->GetRHIHandle(), 0u,
                        argsSSBO->GetRHIHandle(), 0u, 2u, 32u);
                }

                RenderCommand::TextureBarrier();

                for (const u32 attachment : { 0u, 4u })
                {
                    RHI::Barrier toSampled{};
                    toSampled.Resource = gbufferFB->GetColorAttachmentHandle(attachment);
                    toSampled.Before = RHI::Access::ColorAttachmentWrite;
                    toSampled.After = RHI::Access::ShaderSampleRead;
                    api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
                }
            });

        EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 1u)
            << (meshPath ? "the one DrawMeshTasks launch" : "the one MDI-count draw");
        EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);
    };

    auto* vkGbuffer = static_cast<VulkanFramebuffer*>(gbufferFB.Raw());
    const auto capture = [&](TArray64<u8>& albedo, std::vector<i32>& entities)
    {
        TArray64<u8> entityBytes;
        ASSERT_TRUE(vkGbuffer->GetColorAttachmentImage(0)->GetData(albedo, 0));
        ASSERT_TRUE(vkGbuffer->GetColorAttachmentImage(4)->GetData(entityBytes, 0));
        const auto* raw = reinterpret_cast<const i32*>(entityBytes.GetData());
        entities.assign(raw, raw + (entityBytes.Num() / sizeof(i32)));
    };

    // --- chain 1: MDI, count 2 — the reference image ------------------------
    TArray64<u8> mdiAlbedo;
    std::vector<i32> mdiEntities;
    runChain(/*meshPath=*/false, 2u);
    capture(mdiAlbedo, mdiEntities);
    ASSERT_EQ(mdiEntities[static_cast<sizet>(64) * kSize + 32], 7) << "MDI reference must actually draw";
    ASSERT_EQ(mdiEntities[static_cast<sizet>(64) * kSize + 96], 7);

    // --- chain 2: mesh path, count 2 — must produce the SAME image ----------
    TArray64<u8> meshAlbedo;
    std::vector<i32> meshEntities;
    runChain(/*meshPath=*/true, 2u);
    capture(meshAlbedo, meshEntities);

    ASSERT_EQ(meshAlbedo.Num(), mdiAlbedo.Num());
    ASSERT_EQ(meshEntities.size(), mdiEntities.size());
    u32 albedoDiffs = 0;
    sizet const albedoCount = mdiAlbedo.Num();
    for (sizet i = 0; i < albedoCount; ++i)
    {
        // Byte-exact, no tolerance: both routes run the same vertex transform
        // and the same fragment include over the same clusters, so the claim
        // being tested is bit-for-bit identity, not visual similarity. A +/-1
        // slack would quietly accept a genuinely different rasterization.
        if (mdiAlbedo[i] != meshAlbedo[i])
            ++albedoDiffs;
    }
    EXPECT_EQ(albedoDiffs, 0u)
        << "the mesh-shader path must rasterize the identical image (same vertices, same fragment include)";
    u32 entityDiffs = 0;
    sizet const entityCount = mdiEntities.size();
    for (sizet i = 0; i < entityCount; ++i)
    {
        if (mdiEntities[i] != meshEntities[i])
            ++entityDiffs;
    }
    EXPECT_EQ(entityDiffs, 0u) << "entity-id coverage must match exactly — a differing pixel is a "
                                  "differing rasterized footprint, not a shading tolerance";

    // --- chain 3: mesh path, count 1 — the task stage must honour the count -
    runChain(/*meshPath=*/true, 1u);
    {
        TArray64<u8> albedo;
        std::vector<i32> entities;
        capture(albedo, entities);
        EXPECT_EQ(entities[static_cast<sizet>(64) * kSize + 32], 7) << "cluster 0 survives the count cut";
        EXPECT_EQ(entities[static_cast<sizet>(64) * kSize + 96], 0)
            << "args.DrawCount (read by the TASK stage) must bound the launch — cluster 1 must vanish";
    }

    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore)
        << "DrawMeshTasks must ride a real implementation, not stubs";
}

namespace
{
    // Directional hue test (the GL ShaderDebugDrawVisualTest's IsHue, floors
    // kept): per-channel thresholds conflate hues sharing a dominant channel,
    // so compare DIRECTION in RGB space instead.
    [[nodiscard]] bool PixelCarriesHue(const u8* px, const glm::vec3& hue)
    {
        const glm::vec3 pixel(static_cast<f32>(px[0]), static_cast<f32>(px[1]), static_cast<f32>(px[2]));
        const f32 brightest = std::max({ pixel.r, pixel.g, pixel.b });
        const f32 darkest = std::min({ pixel.r, pixel.g, pixel.b });
        if (brightest < 60.0f || (brightest - darkest) < 40.0f)
            return false;
        const f32 length = glm::length(pixel);
        if (length < 1e-3f)
            return false;
        return glm::dot(pixel / length, glm::normalize(hue)) > 0.96f;
    }

    [[nodiscard]] u32 CountHuePixels(const TArray64<u8>& rgba, u32 size, const glm::vec3& hue)
    {
        u32 count = 0;
        for (sizet i = 0; i + 3 < rgba.Num(); i += 4)
        {
            if (PixelCarriesHue(&rgba[i], hue))
                ++count;
        }
        (void)size;
        return count;
    }
} // namespace

// =============================================================================
// VirtualGeometry SOFTWARE rasterizer (#1107): the real VirtualClusterRaster.comp
// on the device, against a GL-convention reference computed on the CPU.
//
// WHY THIS TENANT EXISTS. Both bugs #1106 fixed lived in this shader, and both
// were invisible to every gate the project had:
//
//   * the ndc.z -> window-depth mapping was hard-coded to GL's 0.5/0.5, so on
//     Vulkan — where AdjustProjectionForBackend has ALREADY mapped clip z into
//     [0, w] — every software depth was compressed into [0.5, 1];
//   * the backface cull used GL's window-space determinant sense, so on Vulkan,
//     whose framebuffer y runs the other way, the FRONT faces were culled and
//     the back ones kept.
//
// Neither is a math error an L1-L5 contract test can reach: they are CONVENTION
// errors, and every CPU-side counter (DAG cut, software-rasterized cluster
// count, dispatch size, shader-error count) read identical on both backends.
// The only gate that catches them is one that rasterizes on the device and
// looks at the pixels — which is what this does, and it is the acceptance bar
// the issue set: reverting either fix must turn this red.
//
// HOW THE REFERENCE IS ANCHORED. The camera is authored in GL clip conventions
// and uploaded through RHI::AdjustProjectionForBackend, exactly as production
// does — so the geometry crosses the SAME seam the hardware path crosses, and
// the two bugs are reachable. The expected coverage and the expected window
// depths are then computed on the CPU from the UNADJUSTED GL matrices, using
// GL's own ndc.z * 0.5 + 0.5. That is the "GL reference" the issue asks for,
// spelled analytically rather than taken from a second live context: a Vulkan
// device and a GL context cannot both be current in this process (the fixture
// swaps the process-global backend wholesale), and an analytic reference is
// stronger anyway — it pins the ABSOLUTE answer instead of pinning two backends
// to each other, so it cannot go green by both being wrong the same way.
//
// The one backend-dependent step in the comparison is ROW ORDER: the seam's y
// flip mirrors which visibility-buffer row a world point lands in, exactly as
// it mirrors every other render target, so the reference is read through
// RHI::RenderTargetRowsAreBottomUp(). That is a DIFFERENT consumer of the seam
// from the two under test, which is what makes it useful here — #1106 was two
// independent hard-codings inside individual consumers, and a wrong answer in
// either one still moves the picture against this reference.
//
// It is NOT an independent predicate, and saying so would be false: every
// member of the seam — the projection adjust, the depth mapping, the front-face
// sign and the row order — is a ternary on one private BackendFlips() in
// RHIProjectionSeam.cpp. A regression in THAT flips all four together and the
// comparison would slide along with it. So the block below pins the seam's
// answers absolutely against the backend the fixture selected, which is the
// part the reference genuinely cannot self-check.
//
// TOLERANCE, stated rather than tuned: interior pixels (the reference-covered
// set eroded by one pixel) must match the reference EXACTLY in coverage, and
// their depths to 1e-5. The covered COUNT is allowed to differ by up to 1% of
// the reference, which is the edge-pixel band — the GPU is free to contract the
// edge functions into FMAs, so a pixel centre sitting within an ulp of an edge
// may land either way. Both #1106 bugs move far more than that: the depth bug
// moves every depth by about 0.5, the winding bug moves 100% of the covered set.
// =============================================================================
namespace
{
    // A quad cluster in WORLD space. `FrontFacing` is the authored winding:
    // counter-clockwise seen from the camera (which sits on +z looking at the
    // origin), i.e. what GL and Vulkan must BOTH agree is a front face.
    struct VgSwQuad
    {
        f32 X0;
        f32 X1;
        f32 Y0;
        f32 Y1;
        f32 Z;
        bool FrontFacing;
    };

    // Three clusters, chosen so each assertion below has a single cause:
    //   0 — front-facing, LEFT, at z = 0;
    //   1 — BACK-facing, RIGHT, same size and depth as 0. It must contribute
    //       nothing. Under the #1105 winding bug this is the one that survives
    //       and cluster 0 is the one that vanishes, so the covered set does not
    //       merely shrink — it MOVES, which no tolerance can absorb;
    //   2 — front-facing, TOP-LEFT, at z = 1 (nearer the camera than 0). It sits
    //       wholly inside the LEFT half and clear of cluster 0 in y, so the
    //       half-count assertion below stays a clean statement about cluster 1
    //       alone. Its window
    //       depth must be strictly smaller than cluster 0's, and both must hit
    //       their absolute reference values — the #1106 depth bug remaps both
    //       into [0.5, 1] while preserving their ORDER, so an ordering-only
    //       assertion would miss it and an absolute one does not.
    constexpr std::array<VgSwQuad, 3> kVgSwQuads{
        VgSwQuad{ -0.80f, -0.20f, -0.30f, 0.30f, 0.0f, true },
        VgSwQuad{ 0.20f, 0.80f, -0.30f, 0.30f, 0.0f, false },
        VgSwQuad{ -0.80f, -0.40f, 0.50f, 0.80f, 1.0f, true },
    };

    // The camera, in GL clip conventions (glm RH_NO — the engine authors every
    // projection this way; see RHIProjectionSeam.h). Orthographic so a pixel's
    // expected depth is a plain lerp of the corner depths and the reference has
    // no perspective-divide precision story of its own.
    [[nodiscard]] glm::mat4 VgSwReferenceViewProjection()
    {
        const glm::mat4 projection = glm::ortho(-1.0f, 1.0f, -1.0f, 1.0f, 0.1f, 10.0f);
        const glm::mat4 view =
            glm::lookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        return projection * view;
    }

    // The quad's four corners, in the pooled-vertex order the cluster carries.
    [[nodiscard]] std::array<glm::vec3, 4> VgSwCorners(const VgSwQuad& quad)
    {
        return { glm::vec3{ quad.X0, quad.Y0, quad.Z }, glm::vec3{ quad.X1, quad.Y0, quad.Z },
                 glm::vec3{ quad.X1, quad.Y1, quad.Z }, glm::vec3{ quad.X0, quad.Y1, quad.Z } };
    }

    // The cluster-local index pair. Corner order is CCW seen from +z, so the
    // straight winding is the front face and the reversal is the back one —
    // the SAME six values the GPU index pool carries for this cluster.
    [[nodiscard]] std::array<std::array<u32, 3>, 2> VgSwTriangles(bool frontFacing)
    {
        if (frontFacing)
            return { std::array<u32, 3>{ 0u, 1u, 2u }, std::array<u32, 3>{ 2u, 3u, 0u } };
        return { std::array<u32, 3>{ 2u, 1u, 0u }, std::array<u32, 3>{ 0u, 3u, 2u } };
    }

    // The CPU reference: VirtualClusterRaster.comp's coverage and depth rules
    // replayed in GL window space, expression for expression. Returns the
    // winning window depth per pixel, +inf where nothing covers.
    //
    // Deliberately NOT shared with the shader through any generated artefact:
    // the point is that this is an INDEPENDENT statement of the same contract.
    // The one piece that IS shared is the sub-sample-miss rule, which already
    // has a mirror header precisely because it must not drift (issue #712).
    struct VgSwReference
    {
        // Winning window depth per pixel, +inf where nothing covers.
        std::vector<f32> Depth;
        // Largest barycentric slack any accepted triangle had at this pixel:
        // min(b0, b1, b2), in [0, 1/3]. A pixel sitting ON an edge scores ~0.
        //
        // This exists because two triangles sharing an edge is not a
        // numerically settled case. Quad 0's shared diagonal passes through
        // pixel centres whose edge functions are ~1e-5 against an f32 rounding
        // ulp of ~1e-4 at that magnitude, and the GPU is free to contract the
        // products into FMAs — at which point the two triangles' edge functions
        // stop being exact negations of each other and BOTH can reject the same
        // pixel. That is a legitimate hardware freedom, not a raster bug, so
        // the exact interior comparison excludes such pixels by slack instead
        // of absorbing them into a tolerance that would also hide real damage.
        std::vector<f32> Slack;
    };

    [[nodiscard]] VgSwReference RasterizeVgSwReference(u32 size)
    {
        namespace Coverage = OloEngine::Tests::VirtualRasterCoverage;

        const glm::mat4 viewProjection = VgSwReferenceViewProjection();
        const glm::vec2 viewport{ static_cast<f32>(size), static_cast<f32>(size) };
        VgSwReference out;
        out.Depth.assign(static_cast<sizet>(size) * size, std::numeric_limits<f32>::infinity());
        out.Slack.assign(static_cast<sizet>(size) * size, 0.0f);

        for (const auto& quad : kVgSwQuads)
        {
            const auto corners = VgSwCorners(quad);
            for (const auto& triangle : VgSwTriangles(quad.FrontFacing))
            {
                std::array<glm::vec2, 3> screen{};
                std::array<f32, 3> vertexDepth{};
                for (u32 k = 0; k < 3; ++k)
                {
                    const glm::vec4 clip = viewProjection * glm::vec4(corners[triangle[k]], 1.0f);
                    const glm::vec3 ndc = glm::vec3(clip) / clip.w;
                    screen[k] = ((glm::vec2(ndc) * 0.5f) + 0.5f) * viewport;
                    // GL's window-depth mapping. THE reference value: on Vulkan
                    // the adjusted projection must reach the same number by a
                    // different route (scale 1, bias 0 over an already-[0,1] z).
                    vertexDepth[k] = (ndc.z * 0.5f) + 0.5f;
                }

                // GL window space: a front face has a positive determinant.
                const f32 signedArea = Coverage::SignedArea2(screen[0], screen[1], screen[2]);
                if (signedArea <= 0.0f)
                    continue;

                // The shader's PIXEL-ALIGNED work cap, mirrored before the
                // sample-tight range so the reference rejects exactly the
                // triangles the shader rejects. Inert at today's sizes; without
                // it, a larger kSize or quad would make the reference
                // over-cover and point the failure at the wrong seam.
                const glm::vec2 boxMinF = glm::min(screen[0], glm::min(screen[1], screen[2]));
                const glm::vec2 boxMaxF = glm::max(screen[0], glm::max(screen[1], screen[2]));
                const glm::ivec2 boxMin = glm::ivec2(glm::max(glm::floor(boxMinF), glm::vec2(0.0f)));
                const glm::ivec2 boxMax = glm::ivec2(glm::min(glm::ceil(boxMaxF), viewport - 1.0f));
                if (boxMax.x < boxMin.x || boxMax.y < boxMin.y)
                    continue;
                constexpr i32 kMaxTriangleBBox = 128; // VirtualClusterRaster.comp's own constant
                if (boxMax.x - boxMin.x > kMaxTriangleBBox || boxMax.y - boxMin.y > kMaxTriangleBBox)
                    continue;

                const auto range =
                    Coverage::SampleRangeFromTriangle(screen[0], screen[1], screen[2], viewport);
                if (!range.Covers)
                    continue;

                const f32 invArea = 1.0f / signedArea;
                for (i32 y = range.Min.y; y <= range.Max.y; ++y)
                {
                    for (i32 x = range.Min.x; x <= range.Max.x; ++x)
                    {
                        const glm::vec2 pixel{ static_cast<f32>(x) + 0.5f, static_cast<f32>(y) + 0.5f };
                        const f32 w0 = ((screen[1].x - pixel.x) * (screen[2].y - pixel.y)) -
                                       ((screen[2].x - pixel.x) * (screen[1].y - pixel.y));
                        const f32 w1 = ((screen[2].x - pixel.x) * (screen[0].y - pixel.y)) -
                                       ((screen[0].x - pixel.x) * (screen[2].y - pixel.y));
                        const f32 w2 = ((screen[0].x - pixel.x) * (screen[1].y - pixel.y)) -
                                       ((screen[1].x - pixel.x) * (screen[0].y - pixel.y));
                        if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f)
                            continue;

                        const f32 pixelDepth = std::clamp((vertexDepth[0] * w0 * invArea) +
                                                              (vertexDepth[1] * w1 * invArea) +
                                                              (vertexDepth[2] * w2 * invArea),
                                                          0.0f, 1.0f);
                        const sizet index = (static_cast<sizet>(y) * size) + static_cast<sizet>(x);
                        out.Depth[index] = std::min(out.Depth[index], pixelDepth);
                        out.Slack[index] =
                            std::max(out.Slack[index], std::min({ w0, w1, w2 }) * invArea);
                    }
                }
            }
        }
        return out;
    }

    // Every GPU-side resource VirtualClusterRaster.comp reads or writes, built
    // once and shared by the correctness tenant and the perf bracket below —
    // so the two cannot drift into measuring different scenes.
    struct VgSwScene
    {
        Ref<StorageBuffer> Vertices;
        Ref<StorageBuffer> Indices;
        Ref<StorageBuffer> Clusters;
        Ref<StorageBuffer> Instances;
        Ref<StorageBuffer> SwList;
        Ref<StorageBuffer> Visbuffer;
        Ref<UniformBuffer> Camera;
        Ref<UniformBuffer> RasterUbo;
        UBOStructures::VirtualRasterUBO RasterParams{};
        glm::mat4 ReferenceViewProjection{ 1.0f };

        [[nodiscard]] bool IsComplete() const
        {
            return Vertices && Indices && Clusters && Instances && SwList && Visbuffer && Camera && RasterUbo;
        }

        // SSBO binding points are process-global state and the fixture's other
        // tenants rebind them, so every dispatch re-publishes the whole set.
        void BindAll() const
        {
            Vertices->Bind();
            Indices->Bind();
            Clusters->Bind();
            Instances->Bind();
            SwList->Bind();
            Visbuffer->Bind();
            Camera->Bind();
        }
    };

    [[nodiscard]] VgSwScene CreateVgSwScene(u32 size)
    {
        constexpr u32 kClusterCount = static_cast<u32>(kVgSwQuads.size());
        VgSwScene scene;

        // Pooled exactly the way VirtualMeshRegistry pools a cooked mesh: one
        // vertex arena, one CLUSTER-LOCAL index arena, and per-cluster
        // VertexBase/IndexBase windows into them. Cluster-local indices are what
        // make the bases load-bearing — a raster that ignored VertexBase would
        // draw cluster 0 three times over.
        std::array<VirtualGpuVertex, 4 * kClusterCount> vertices{};
        std::array<u32, 6 * kClusterCount> indices{};
        std::array<VirtualClusterGpuRecord, kClusterCount> clusters{};
        for (u32 c = 0; c < kClusterCount; ++c)
        {
            const auto corners = VgSwCorners(kVgSwQuads[c]);
            for (u32 k = 0; k < 4; ++k)
            {
                vertices[(c * 4u) + k].PositionU = glm::vec4(corners[k], 0.0f);
                vertices[(c * 4u) + k].NormalV = glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);
            }
            const auto triangles = VgSwTriangles(kVgSwQuads[c].FrontFacing);
            for (u32 t = 0; t < 2; ++t)
            {
                for (u32 k = 0; k < 3; ++k)
                    indices[(c * 6u) + (t * 3u) + k] = triangles[t][k];
            }
            clusters[c].VertexBase = c * 4u;
            clusters[c].IndexBase = c * 6u;
            clusters[c].IndexCount = 6u;
            clusters[c].VertexCount = 4u;
        }

        scene.Vertices =
            StorageBuffer::Create(static_cast<u32>(sizeof(vertices)), ShaderBindingLayout::SSBO_VIRTUAL_VERTICES);
        scene.Indices =
            StorageBuffer::Create(static_cast<u32>(sizeof(indices)), ShaderBindingLayout::SSBO_VIRTUAL_INDICES);
        scene.Clusters =
            StorageBuffer::Create(static_cast<u32>(sizeof(clusters)), ShaderBindingLayout::SSBO_VIRTUAL_CLUSTERS);
        if (!scene.Vertices || !scene.Indices || !scene.Clusters)
            return scene;
        scene.Vertices->SetData(vertices.data(), static_cast<u32>(sizeof(vertices)));
        scene.Indices->SetData(indices.data(), static_cast<u32>(sizeof(indices)));
        scene.Clusters->SetData(clusters.data(), static_cast<u32>(sizeof(clusters)));

        VirtualInstanceGpuRecord instance{}; // identity transform, Flags 0 => single-sided
        instance.EntityID = 11;
        instance.ClusterCount = kClusterCount;
        scene.Instances =
            StorageBuffer::Create(sizeof(VirtualInstanceGpuRecord), ShaderBindingLayout::SSBO_VIRTUAL_INSTANCES);
        if (!scene.Instances)
            return scene;
        scene.Instances->SetData(&instance, sizeof(instance));

        // The software work list, in the shape the cull writes:
        // { uint Count; uint DispatchX, DispatchY, DispatchZ; VisibleCluster[] }.
        // The header's dispatch triple is what VirtualRasterArgs.comp authors in
        // production; seeded here because these tenants dispatch directly.
        struct VgSwListHeader
        {
            u32 Count;
            u32 DispatchX;
            u32 DispatchY;
            u32 DispatchZ;
        };
        static_assert(sizeof(VgSwListHeader) == 16, "the SW list header is four words");

        TArray64<u8> swListBytes(sizeof(VgSwListHeader) + (kClusterCount * sizeof(VirtualVisibleCluster)));
        {
            const VgSwListHeader header{ kClusterCount, kClusterCount, 1u, 1u };
            std::memcpy(swListBytes.GetData(), &header, sizeof(header));
            std::array<VirtualVisibleCluster, kClusterCount> records{};
            for (u32 c = 0; c < kClusterCount; ++c)
            {
                records[c].InstanceIndex = 0u;
                records[c].ClusterIndex = c;
            }
            std::memcpy(swListBytes.GetData() + sizeof(header), records.data(), sizeof(records));
        }
        // DynamicCopy, matching VirtualMeshRegistry: the usage decides the VMA
        // memory class, and DynamicDraw would put the buffer every inner-loop
        // atomicMin targets in host-visible memory rather than the device-local
        // one production rasterizes into — which would quietly make the perf
        // bracket below measure a different buffer than the one that ships.
        scene.SwList =
            StorageBuffer::Create(static_cast<u32>(swListBytes.Num()), ShaderBindingLayout::SSBO_VIRTUAL_SW_LIST,
                                  StorageBufferUsage::DynamicCopy);
        if (!scene.SwList)
            return scene;
        scene.SwList->SetData(swListBytes.GetData(), static_cast<u32>(swListBytes.Num()));

        // uvec2 per pixel: .y = depth bits (atomicMin), .x = payload.
        scene.Visbuffer = StorageBuffer::Create(size * size * 2u * static_cast<u32>(sizeof(u32)),
                                                ShaderBindingLayout::SSBO_VIRTUAL_VISBUFFER,
                                                StorageBufferUsage::DynamicCopy);
        if (!scene.Visbuffer)
            return scene;

        // The camera, across the production seam: authored in GL clip
        // conventions and uploaded through RHI::AdjustProjectionForBackend,
        // exactly as production does. Without that crossing neither #1106 bug
        // is reachable from a test.
        scene.ReferenceViewProjection = VgSwReferenceViewProjection();
        ShaderBindingLayout::CameraUBO cameraData{};
        cameraData.ViewProjection = RHI::AdjustProjectionForBackend(scene.ReferenceViewProjection);
        cameraData.View = glm::mat4(1.0f);
        cameraData.Projection = cameraData.ViewProjection;
        cameraData.Position = glm::vec3(0.0f, 0.0f, 3.0f);
        cameraData.PrevViewProjection = cameraData.ViewProjection;
        scene.Camera =
            UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
        if (!scene.Camera)
            return scene;
        scene.Camera->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());

        // The raster parameters, filled by the PRODUCTION helpers. This is the
        // load-bearing line of the whole harness: DepthScale/DepthBias/
        // FrontFaceSign come from RHI::NdcToWindowDepthScaleBias() and
        // RHI::WindowSpaceFrontFaceSign(), not from constants written here.
        // Revert either helper's Vulkan branch and the tenant below goes red;
        // hard-coding them here would have made it green on the very frames
        // #1106 shipped broken.
        scene.RasterParams.ViewportWidth = size;
        scene.RasterParams.ViewportHeight = size;
        scene.RasterParams.Phase = 0;
        scene.RasterParams.OverdrawScale = 0.0f;
        scene.RasterParams.SwListCapacity = kClusterCount;
        {
            const glm::vec2 depthMap = RHI::NdcToWindowDepthScaleBias();
            scene.RasterParams.DepthScale = depthMap.x;
            scene.RasterParams.DepthBias = depthMap.y;
        }
        scene.RasterParams.FrontFaceSign = RHI::WindowSpaceFrontFaceSign();
        scene.RasterUbo = UniformBuffer::Create(UBOStructures::VirtualRasterUBO::GetSize(),
                                                ShaderBindingLayout::UBO_VIRTUAL_RASTER);
        return scene;
    }
} // namespace

TEST_F(VulkanPassSuite, VirtualGeometrySoftwareRasterMatchesTheGLReference)
{
    constexpr u32 kSize = 128;
    constexpr u32 kClusterCount = static_cast<u32>(kVgSwQuads.size());
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();
    const u64 unfedBefore = api.GetUnfedStorageBindingCount();

    // --- the seam itself, pinned absolutely ----------------------------------
    // Everything below compares the GPU against a reference that is READ through
    // the seam, so a seam that flipped as a whole would move both sides
    // together. These four are the seam's whole surface and they all answer one
    // private BackendFlips(); asserting the Vulkan answers here is what stops a
    // regression in that predicate from passing silently.
    ASSERT_EQ(RendererAPI::GetAPI(), RendererAPI::API::Vulkan)
        << "the fixture must have switched the process-global backend to Vulkan";
    EXPECT_FLOAT_EQ(RHI::WindowSpaceFrontFaceSign(), -1.0f) << "Vulkan's window-space front-face sign is -1";
    EXPECT_FLOAT_EQ(RHI::NdcToWindowDepthScaleBias().x, 1.0f)
        << "on Vulkan the adjusted projection already put ndc.z in [0,1], so the scale is 1";
    EXPECT_FLOAT_EQ(RHI::NdcToWindowDepthScaleBias().y, 0.0f) << "...and the bias is 0";
    EXPECT_FALSE(RHI::RenderTargetRowsAreBottomUp()) << "Vulkan render targets are top-down";

    // --- the REAL software rasterizer ---------------------------------------
    // The portable two-pass variant, not the INT64 one: this device enables
    // shaderBufferInt64Atomics but not shaderInt64, so the 64-bit module would
    // fail vkCreateShaderModule and trip the fixture's zero-validation-error
    // gate for a reason that has nothing to do with this test (the long note on
    // MigratedComputeShadersCompileOnVulkan owns that gap). Production demotes
    // to exactly this variant on the same device, so this IS the shipped path here.
    auto rasterShader = ComputeShader::Create("assets/shaders/compute/VirtualClusterRaster.comp");
    ASSERT_TRUE(rasterShader);
    ASSERT_TRUE(rasterShader->IsValid())
        << "VirtualClusterRaster.comp must compile through shaderc for the Vulkan target";

    VgSwScene scene = CreateVgSwScene(kSize);
    ASSERT_TRUE(scene.IsComplete()) << "the hand-authored cluster set failed to allocate on the device";

    SubmitFrame(
        [&]()
        {
            RenderCommand::ClearBufferUInt(scene.Visbuffer->GetRHIHandle(), 0xFFFFFFFFu);
            RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage);

            rasterShader->Bind();
            scene.BindAll();

            // The portable variant's two phases, exactly as the pass drives
            // them: phase 0 atomic-min-compacts the depth word, phase 1
            // plain-writes the winning payload where the depth bits match.
            for (const u32 phase : { 0u, 1u })
            {
                scene.RasterParams.Phase = phase;
                scene.RasterUbo->SetData(&scene.RasterParams, sizeof(scene.RasterParams));
                scene.RasterUbo->Bind();
                RenderCommand::DispatchCompute(kClusterCount, 1, 1);
                RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage);
            }
        });

    // --- readback ------------------------------------------------------------
    std::vector<u32> visbuffer(static_cast<sizet>(kSize) * kSize * 2u);
    scene.Visbuffer->GetData(visbuffer.data(), scene.Visbuffer->GetSize());

    const VgSwReference reference = RasterizeVgSwReference(kSize);

    // The seam's y flip mirrors which row a world point lands in, exactly as it
    // does for every other render target. Read the GL-space reference through
    // the row-order predicate rather than through either seam under test.
    const bool bottomUp = RHI::RenderTargetRowsAreBottomUp();
    const auto referenceAt = [&](u32 x, u32 y)
    {
        const u32 row = bottomUp ? y : (kSize - 1u - y);
        return reference.Depth[(static_cast<sizet>(row) * kSize) + x];
    };
    const auto slackAt = [&](u32 x, u32 y)
    {
        const u32 row = bottomUp ? y : (kSize - 1u - y);
        return reference.Slack[(static_cast<sizet>(row) * kSize) + x];
    };
    const auto depthBitsAt = [&](u32 x, u32 y)
    {
        return visbuffer[(((static_cast<sizet>(y) * kSize) + x) * 2u) + 1u];
    };
    const auto coveredAt = [&](u32 x, u32 y)
    {
        return depthBitsAt(x, y) != 0xFFFFFFFFu;
    };

    // --- the raster ran at all ----------------------------------------------
    u32 covered = 0;
    u32 referenceCovered = 0;
    for (u32 y = 0; y < kSize; ++y)
    {
        for (u32 x = 0; x < kSize; ++x)
        {
            covered += coveredAt(x, y) ? 1u : 0u;
            referenceCovered += std::isfinite(referenceAt(x, y)) ? 1u : 0u;
        }
    }
    ASSERT_GT(referenceCovered, 0u)
        << "the reference itself covers nothing — the fixture is wrong, not the shader";
    ASSERT_GT(covered, 0u) << "the visibility buffer is empty: the software rasterizer wrote nothing on Vulkan";

    // --- coverage against the GL reference ----------------------------------
    // The count carries a 1% band for the edge-pixel ulp story (see the header);
    // the interior comparison below carries none.
    const u32 countTolerance = std::max(1u, referenceCovered / 100u);
    EXPECT_NEAR(static_cast<f64>(covered), static_cast<f64>(referenceCovered),
                static_cast<f64>(countTolerance))
        << "covered-pixel count drifted from the GL reference (" << covered << " vs " << referenceCovered
        << ")";

    // Interior pixels — reference-covered with all four reference neighbours
    // covered too — must match exactly, in coverage AND in depth. This is the
    // assertion both #1106 bugs fail: the winding bug empties the left half and
    // fills the right, the depth bug leaves coverage alone and moves every
    // depth by about 0.5.
    // Slack below this is "on a shared edge": ~1e-7 is the barycentric
    // uncertainty an f32 ulp buys at these triangle areas, so 1e-4 is three
    // orders clear of it — while a pixel one whole pixel inside an edge of
    // these ~38 px triangles scores ~0.05, five hundred times the threshold.
    // So this cannot swallow real damage, and the count below is asserted to
    // stay a small minority in case a future geometry change makes it try.
    constexpr f32 kEdgeSlackFloor = 1e-4f;
    u32 interiorChecked = 0;
    u32 interiorMisses = 0;
    u32 edgeAmbiguous = 0;
    f64 worstDepthError = 0.0;
    for (u32 y = 1; y + 1 < kSize; ++y)
    {
        for (u32 x = 1; x + 1 < kSize; ++x)
        {
            const f32 expected = referenceAt(x, y);
            if (!std::isfinite(expected))
                continue;
            if (!std::isfinite(referenceAt(x - 1u, y)) || !std::isfinite(referenceAt(x + 1u, y)) ||
                !std::isfinite(referenceAt(x, y - 1u)) || !std::isfinite(referenceAt(x, y + 1u)))
            {
                continue;
            }
            // A pixel the reference only just accepts sits on the diagonal two
            // triangles share; under FMA contraction both may reject it. Not a
            // raster defect — excluded, and counted so the exclusion is visible.
            if (slackAt(x, y) < kEdgeSlackFloor)
            {
                ++edgeAmbiguous;
                continue;
            }
            ++interiorChecked;
            if (!coveredAt(x, y))
            {
                ++interiorMisses;
                continue;
            }
            const f32 actual = std::bit_cast<f32>(depthBitsAt(x, y));
            worstDepthError = std::max(worstDepthError, std::abs(static_cast<f64>(actual - expected)));
        }
    }
    ASSERT_GT(interiorChecked, 100u) << "too few interior pixels to be a meaningful comparison";
    EXPECT_LT(edgeAmbiguous, interiorChecked / 10u)
        << edgeAmbiguous << " of " << (edgeAmbiguous + interiorChecked)
        << " interior pixels were excluded as shared-edge ambiguous — the exclusion is meant to be a "
           "thin diagonal, not a way to avoid comparing the picture";
    EXPECT_EQ(interiorMisses, 0u)
        << interiorMisses << " of " << interiorChecked
        << " interior pixels the GL reference covers are empty in the Vulkan visibility buffer";
    EXPECT_LT(worstDepthError, 1e-5)
        << "window depths disagree with the GL reference by " << worstDepthError
        << " — RHI::NdcToWindowDepthScaleBias() is the seam that decides this (issue #1106)";

    // --- the backface half, spelled as its own contract ----------------------
    // Cluster 1 is the mirror image of cluster 0 on the other side of centre.
    // Under the correct cull sense the left half carries every covered pixel of
    // the pair and the right half carries none; under GL's sense on Vulkan the
    // two swap. Counting halves makes the failure name itself instead of showing
    // up as a large but anonymous coverage delta.
    u32 leftCovered = 0;
    u32 rightCovered = 0;
    for (u32 y = 0; y < kSize; ++y)
    {
        for (u32 x = 0; x < kSize / 2u; ++x)
            leftCovered += coveredAt(x, y) ? 1u : 0u;
        for (u32 x = kSize / 2u; x < kSize; ++x)
            rightCovered += coveredAt(x, y) ? 1u : 0u;
    }
    EXPECT_GT(leftCovered, 0u) << "the FRONT-facing cluster was culled — the backface sense is inverted "
                                  "(RHI::WindowSpaceFrontFaceSign(), issue #1105)";
    EXPECT_EQ(rightCovered, 0u) << rightCovered
                                << " pixels came from the BACK-facing cluster: the software raster is "
                                   "keeping back faces and dropping front ones (issue #1105)";

    // --- the depth half, as absolute values ---------------------------------
    // Cluster 2 sits one unit nearer the camera than cluster 0, so its window
    // depth must be both SMALLER and equal to its own reference. The #1106 bug
    // preserves the ordering, so only the absolute check catches it.
    const auto probeDepth = [&](f32 worldX, f32 worldY, f32 worldZ) -> std::pair<f32, f32>
    {
        const glm::vec4 clip = scene.ReferenceViewProjection * glm::vec4(worldX, worldY, worldZ, 1.0f);
        const glm::vec3 ndc = glm::vec3(clip) / clip.w;
        const glm::vec2 screen = ((glm::vec2(ndc) * 0.5f) + 0.5f) * glm::vec2(kSize, kSize);
        const u32 x = static_cast<u32>(std::clamp(screen.x, 0.0f, static_cast<f32>(kSize - 1u)));
        const u32 glRow = static_cast<u32>(std::clamp(screen.y, 0.0f, static_cast<f32>(kSize - 1u)));
        const u32 y = bottomUp ? glRow : (kSize - 1u - glRow);
        return { std::bit_cast<f32>(depthBitsAt(x, y)), referenceAt(x, y) };
    };
    const auto [nearDepth, nearExpected] = probeDepth(-0.6f, 0.65f, 1.0f); // cluster 2
    const auto [farDepth, farExpected] = probeDepth(-0.5f, 0.0f, 0.0f);    // cluster 0
    ASSERT_TRUE(std::isfinite(nearExpected) && std::isfinite(farExpected))
        << "the probes missed the authored clusters — the fixture is wrong, not the shader";
    EXPECT_NEAR(nearDepth, nearExpected, 1e-5f) << "cluster 2's window depth";
    EXPECT_NEAR(farDepth, farExpected, 1e-5f) << "cluster 0's window depth";
    EXPECT_LT(nearDepth, farDepth) << "the nearer cluster must own the smaller window depth";

    // --- the backend-shaped nets this suite runs everywhere ------------------
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore)
        << "the compute dispatch, the buffer clear and the SSBO readback must ride real "
           "implementations, not stubs";
    EXPECT_EQ(api.GetUnfedStorageBindingCount(), unfedBefore)
        << "a storage binding published the frame arena's null block — the raster read a zero-filled "
           "stand-in";
}

// =============================================================================
// VirtualGeometry software raster — the PERF BRACKET on Vulkan (#1107 step 2).
//
// GPUPassTimerPool already stamps RHI::QueryType::Timestamp on both backends
// (glQueryCounter / vkCmdWriteTimestamp, nanoseconds either way), and
// VirtualGeometryPass already opens "SwRaster" and "Resolve" sub-passes inside
// its own bracket — so the instrument exists and the sub-passes show up in
// olo_perf_pass_timings on a live Vulkan editor. What was missing was a HARNESS:
// something that drives the bracket on a Vulkan device from the test suite, so
// an A/B on the software rasterizer can be measured here instead of by hand.
//
// WHAT THIS ASSERTS, AND WHAT IT DELIBERATELY DOES NOT. It asserts that the
// bracket RESOLVES on Vulkan and reports a finite, positive, sanely-bounded
// GPU time under the production sub-pass name. It pins no threshold and no
// baseline: per `oloengine-perf-tests-are-dev-workstation-only` the perf half is
// a workstation instrument rather than a CI gate, and a number measured on one
// box in a shared-runner process is not a contract. The measured value is
// printed on a `vg-sw-raster-timing` line so the same binary run against two
// versions of VirtualClusterRaster.comp — shaders are runtime assets — gives a
// direct A/B, the way VirtualRasterSubSampleEvidenceTest's `visbuffer-digest`
// line does for correctness.
//
// POLLUTION GUARD. GPUPassTimerPool is a process singleton whose query objects
// are minted through RenderCommand::CreateQueries, i.e. on whichever backend was
// selected at Initialize time. In a full single-process run the GL renderer has
// usually already initialised it, and re-arming it here would hand the GL
// renderer Vulkan query handles for the rest of the run — the singleton
// re-arming class #1074 / #1090 exist about. So this tenant only runs when the
// pool is cold, and SKIPs (never fails, never silently no-ops) when it is not.
// That makes it an isolated-run instrument, which is exactly what it is for.
// =============================================================================
// A reused Vulkan slot still exposes its old availability/value while the new
// reset is merely recorded. Exercise all facade query kinds without relying on
// GPU load or timestamp ordering to make that window happen.
TEST_F(VulkanPassSuite, ReusedQueriesWaitForTheirOwnSubmissionGeneration)
{
    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    for (const auto type : { RHI::QueryType::Timestamp, RHI::QueryType::TimeElapsed,
                             RHI::QueryType::OcclusionAnySamples })
    {
        SCOPED_TRACE(static_cast<int>(type));
        std::array<RHI::ResourceHandle, 1> queries{};
        api.CreateQueries(type, queries);
        ASSERT_TRUE(queries[0].IsValid());
        for (u32 generation = 0; generation < 4; ++generation)
        {
            SCOPED_TRACE(generation);
            SubmitFrame(
                [&]()
                {
                    if (type == RHI::QueryType::Timestamp)
                    {
                        EXPECT_TRUE(api.WriteTimestamp(queries[0]));
                    }
                    else
                    {
                        api.BeginQuery(type, queries[0]);
                        EXPECT_FALSE(api.IsQueryResultAvailable(queries[0]));
                        api.EndQuery(type);
                    }
                    if (generation > 0)
                    {
                        const auto* entry = VulkanQueryRegistry::Get().Lookup(queries[0]);
                        ASSERT_NE(entry, nullptr);
                        std::array<u64, 2> oldResult{};
                        ASSERT_EQ(vkGetQueryPoolResults(m_Device->GetDevice(), entry->Pool, entry->Index, 1,
                                                        sizeof(oldResult), oldResult.data(), sizeof(oldResult),
                                                        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT),
                                  VK_SUCCESS);
                        EXPECT_NE(oldResult[1], 0u) << "the previous generation is still available on the device";
                    }
                    EXPECT_FALSE(api.IsQueryResultAvailable(queries[0]));
                    u64 result = 123u;
                    EXPECT_FALSE(api.TryGetQueryResultU64(queries[0], result));
                    EXPECT_EQ(result, 123u) << "a rejected read must leave the caller value untouched";
                },
                [&]()
                {
                    // The owner has submitted but has NOT waited or latched
                    // Completed. A blocking facade read must wait for this proof.
                    u64 result = 0u;
                    EXPECT_TRUE(api.TryGetQueryResultU64(queries[0], result));
                    EXPECT_TRUE(api.IsQueryResultAvailable(queries[0]));
                });
            EXPECT_TRUE(api.IsQueryResultAvailable(queries[0]));
        }
        api.DeleteQueries(queries);
    }
}

TEST_F(VulkanPassSuite, FlushedAndDiscardedQueryGenerationsDoNotFollowResumedWrites)
{
    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    std::array<RHI::ResourceHandle, 1> queries{};
    api.CreateQueries(RHI::QueryType::Timestamp, queries);
    ASSERT_TRUE(queries[0].IsValid());
    SubmitFrame([&]()
                { EXPECT_TRUE(api.WriteTimestamp(queries[0])); });

    for (const bool submitFlush : { true, false })
    {
        SCOPED_TRACE(submitFlush);
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &m_Cmd;
        ASSERT_EQ(vkResetCommandBuffer(m_Cmd, 0), VK_SUCCESS);
        ASSERT_EQ(vkBeginCommandBuffer(m_Cmd, &begin), VK_SUCCESS);
        auto completion = api.BeginRecording(m_Cmd);
        EXPECT_TRUE(api.WriteTimestamp(queries[0]));
        ASSERT_EQ(api.SuspendRecordingForFlush(), m_Cmd);
        ASSERT_EQ(vkEndCommandBuffer(m_Cmd), VK_SUCCESS);
        if (submitFlush)
        {
            ASSERT_EQ(vkResetFences(m_Device->GetDevice(), 1, &m_Fence), VK_SUCCESS);
            ASSERT_EQ(vkQueueSubmit(m_Device->GetQueue(), 1, &submit, m_Fence), VK_SUCCESS);
            ASSERT_EQ(vkWaitForFences(m_Device->GetDevice(), 1, &m_Fence, VK_TRUE, UINT64_MAX), VK_SUCCESS);
        }
        completion = api.RetireFlushedRecording(submitFlush);
        EXPECT_EQ(api.IsQueryResultAvailable(queries[0]), submitFlush);

        // Reset discards the unsubmitted arm exactly as a failed flush does.
        ASSERT_EQ(vkResetCommandBuffer(m_Cmd, 0), VK_SUCCESS);
        ASSERT_EQ(vkBeginCommandBuffer(m_Cmd, &begin), VK_SUCCESS);
        api.ResumeRecordingAfterFlush(m_Cmd);
        // Keep the discarded query untouched: a successful final submission
        // must not revive it. The successful-flush arm rewrites the same slot
        // and must not inherit the flushed generation's completed proof.
        if (submitFlush)
        {
            EXPECT_TRUE(api.WriteTimestamp(queries[0]));
        }
        EXPECT_FALSE(api.IsQueryResultAvailable(queries[0]));
        u64 result = 123u;
        EXPECT_FALSE(api.TryGetQueryResultU64(queries[0], result));
        api.EndRecording();
        ASSERT_EQ(vkEndCommandBuffer(m_Cmd), VK_SUCCESS);
        ASSERT_EQ(vkResetFences(m_Device->GetDevice(), 1, &m_Fence), VK_SUCCESS);
        ASSERT_EQ(vkQueueSubmit(m_Device->GetQueue(), 1, &submit, m_Fence), VK_SUCCESS);
        completion->SubmittedFence = m_Fence;
        ASSERT_EQ(vkWaitForFences(m_Device->GetDevice(), 1, &m_Fence, VK_TRUE, UINT64_MAX), VK_SUCCESS);
        completion->Completed = true;
        EXPECT_EQ(api.IsQueryResultAvailable(queries[0]), submitFlush);
    }
    api.DeleteQueries(queries);
}

TEST_F(VulkanPassSuite, VirtualGeometrySoftwareRasterReportsGpuTimingsOnVulkan)
{
    auto& timers = GPUPassTimerPool::GetInstance();
    if (timers.IsInitialized())
    {
        GTEST_SKIP() << "GPUPassTimerPool is already armed by another backend in this process — its "
                        "query objects belong to that backend. Run this test in isolation "
                        "(--gtest_filter=VulkanPassSuite.VirtualGeometrySoftwareRasterReportsGpuTimingsOnVulkan).";
    }

    constexpr u32 kSize = 128;
    constexpr u32 kClusterCount = static_cast<u32>(kVgSwQuads.size());
    // Enough frames that the pool's 4-slot ring has resolved at least one full
    // frame by the time the results are read (results land 1-3 frames after
    // issue and are never waited on).
    constexpr u32 kFrames = GPUPassTimerPool::kSlotCount * 2u;

    auto rasterShader = ComputeShader::Create("assets/shaders/compute/VirtualClusterRaster.comp");
    ASSERT_TRUE(rasterShader && rasterShader->IsValid());

    VgSwScene scene = CreateVgSwScene(kSize);
    ASSERT_TRUE(scene.IsComplete()) << "the hand-authored cluster set failed to allocate on the device";

    timers.Initialize(16);
    ASSERT_TRUE(timers.IsInitialized());

    for (u32 frame = 0; frame < kFrames; ++frame)
    {
        // A SLOT index, not a frame counter: the arena holds kFramesInFlight (2)
        // slots and asserts on anything past them. Alternating slots is also the
        // honest thing to drive — it exercises the same reuse-after-two-frames
        // lifetime a real frame loop gives every arena allocation.
        VulkanFrameArena::Get().BeginFrame(frame % 2u);
        SubmitFrame(
            [&]()
            {
                timers.BeginFrame();
                timers.BeginPass("VirtualGeometryPass");

                RenderCommand::ClearBufferUInt(scene.Visbuffer->GetRHIHandle(), 0xFFFFFFFFu);
                RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage);

                // The bracket opens where the pass opens it: after the clear and
                // its barrier, around the dispatches only.
                timers.BeginSubPass("SwRaster");
                rasterShader->Bind();
                scene.BindAll();
                for (const u32 phase : { 0u, 1u })
                {
                    scene.RasterParams.Phase = phase;
                    scene.RasterUbo->SetData(&scene.RasterParams, sizeof(scene.RasterParams));
                    scene.RasterUbo->Bind();
                    RenderCommand::DispatchCompute(kClusterCount, 1, 1);
                    RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage);
                }
                timers.EndSubPass();

                timers.EndPass();
                timers.EndFrame();
            });
    }

    // ONE snapshot: the passes, the frame span and the frame identity all
    // have to describe the same resolved frame (#1337).
    const GPUPassTimerPool::FrameTimings resolved = timers.GetLastFrameTimings();
    const TArray<GPUPassTimerPool::PassTiming>& timings = resolved.Passes;
    const u64 resolvedFrame = resolved.FrameNumber;
    const GpuTimingSample frameSample = resolved.Frame;

    // Retire the query objects while this fixture's device is still alive — a
    // VkQueryPool outliving vkDestroyDevice is a validation error the suite's
    // zero-error gate reports, and the pool must go back to cold for the next
    // test in the process either way.
    vkDeviceWaitIdle(m_Device->GetDevice());
    timers.Shutdown();
    EXPECT_FALSE(timers.IsInitialized()) << "the pool must be left cold for the rest of the process";

    ASSERT_GT(resolvedFrame, 0u)
        << "GPUPassTimerPool resolved no frame at all on Vulkan after " << kFrames
        << " submitted frames — vkCmdWriteTimestamp or the result readback is not reaching the device";

    const auto swRaster = std::ranges::find_if(timings, [](const GPUPassTimerPool::PassTiming& timing)
                                               { return timing.Name == "VirtualGeometryPass/SwRaster"; });
    ASSERT_NE(swRaster, timings.end())
        << "the SwRaster sub-pass bracket produced no timing on Vulkan; " << timings.Num()
        << " pass timing(s) resolved";

    // Finite, positive, and NESTED. There is deliberately no elapsed-time
    // ceiling here: this file cannot know how slow a conforming device is
    // allowed to be, and an absolute millisecond bound in a test that exists to
    // be an instrument rather than a gate is just a flake waiting for a slower
    // box (an earlier revision of this tenant had a 100 ms one — it asserted a
    // performance budget while claiming to check a unit conversion, which it
    // could not actually do since a mis-scaled period moves both timings the
    // same way).
    //
    // What IS checkable without knowing the hardware is the bracketing: the
    // SwRaster sub-pass is opened and closed inside the pass, which is opened
    // and closed inside the frame, so its span cannot exceed the frame's. That
    // is an invariant of the pool's own nesting at any speed on any device, and
    // it is what a mismatched BeginSubPass/EndSubPass pair — the harness bug
    // this tenant could plausibly grow — actually violates.
    // VALIDITY FIRST, and it is an assertion rather than a skip: this tenant
    // exists to prove vkCmdWriteTimestamp and the readback reach the device, so
    // "the sample is not a measurement" is the failure it is looking for. Since
    // #1337 the reason is in the status instead of being flattened to 0.0.
    ASSERT_TRUE(swRaster->IsValid())
        << "SwRaster produced no GPU measurement on Vulkan: " << ToString(swRaster->Sample.Status) << " — "
        << DescribeGpuTimingStatus(swRaster->Sample.Status);
    ASSERT_TRUE(frameSample.IsValid())
        << "the frame span produced no GPU measurement on Vulkan: " << ToString(frameSample.Status) << " — "
        << DescribeGpuTimingStatus(frameSample.Status);

    const f64 swRasterMs = swRaster->Sample.GpuMs;
    const f64 frameMs = frameSample.GpuMs;
    EXPECT_TRUE(std::isfinite(swRasterMs)) << "SwRaster GPU time is not finite";
    EXPECT_GT(swRasterMs, 0.0) << "SwRaster GPU time resolved as zero — the timestamps did not bracket work";
    EXPECT_TRUE(std::isfinite(frameMs)) << "the frame GPU time is not finite";
    EXPECT_GE(frameMs, 0.0);
    EXPECT_LE(swRasterMs, frameMs)
        << "the SwRaster sub-pass (" << swRasterMs << " ms) outlasted the frame it nests inside (" << frameMs
        << " ms) — the sub-pass bracket is mismatched";

    // The nesting is also STATED by the producer now, not inferred from the
    // name: a mismatched BeginSubPass/EndSubPass pair that still produced a
    // plausible duration would pass the span check above but not this one.
    EXPECT_TRUE(swRaster->IsSubPass) << "SwRaster must be published as a sub-pass bracket";
    EXPECT_EQ(swRaster->ParentName.ToView(), "VirtualGeometryPass");

    // The A/B line. Shaders are runtime assets, so the same binary against two
    // versions of VirtualClusterRaster.comp compares directly on this number.
    std::cout << "vg-sw-raster-timing clusters=" << kClusterCount << " viewport=" << kSize << "x" << kSize
              << " sw_raster_ms=" << swRasterMs << " frame_ms=" << frameMs << " resolved_frame=" << resolvedFrame
              << " age_frames=" << resolved.AgeFrames << " dropped_slots=" << resolved.DroppedSlots << std::endl;
}

// =============================================================================
// ShaderDebugDraw (#691): the GPU-pushable debug channels'
// DRAW side + the stats readback ring, through the REAL pass in the graph.
//
// One line + one AABB go through the CPU appenders into the SAME channel
// SSBOs the GLSL push helpers append to; BeginFrame uploads them; the pass
// then issues one DrawArraysIndirect PER CHANNEL (7 draws — the channel's
// own 32-byte header IS the DrawArraysIndirectCommand), narrowed to colour 0
// with depth-test-no-write against the producer's scene. Pinned:
//   * vkCmdDrawIndirect from a resolved StorageBuffer handle (the channels
//     now carry INDIRECT_BUFFER usage);
//   * the primitives REACH pixels (directional hue counts — red line,
//     yellow AABB — over the black producer pattern);
//   * the readback ring: StageStatsForReadback mints DeviceToHost staging
//     buffers (CreateBufferHandle + AllocateBufferStorage) and records
//     vkCmdCopyBuffer header copies (CopyBufferSubData) INSIDE the pass;
//     next frame's ReadbackStats reads the persistent mappings
//     (ReadBufferSubData) — the A7 frames-in-flight discipline (this frame
//     copies, the NEXT frame reads after the fence);
//   * the empty channels draw too (instanceCount 0 costs nothing): 8
//     prepared draws (producer + 7), zero dropped, ZERO stub hits across
//     the whole tenant — the ring and the indirect draw must be real.
// =============================================================================
TEST_F(VulkanPassSuite, ShaderDebugDrawIndirectDrawsChannelsAndReadsBackStats)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());

    // Mid-suite the channels already exist with GL currency (Renderer3D::Init
    // owns them): tear that version down and flag TearDown to re-init it on
    // the restored GL backend — the amendment (34) two-way discipline. (The
    // GL objects' dtors are direct GL calls, which is exactly why this only
    // happens when the production renderer is up: with it up, glad is loaded
    // and a context exists.) The stub baseline is taken AFTER this teardown:
    // its DeleteBuffer calls route GL-currency staging handles into the
    // Vulkan raw-registry guard, which counts them as stubs by design.
    if (ShaderDebugDraw::IsInitialised())
    {
        m_ReinitShaderDebugDrawOnTearDown = true;
        ShaderDebugDraw::Shutdown();
    }
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    auto patternTexture = MakeSolidTexture(kSize, 0, 0, 0, 255); // black: hue floors never match it
    ASSERT_NE(patternTexture, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));

    // Channels + params UBO come up on the Vulkan backend (device-lifetime
    // statics — Shutdown() below releases them before device teardown).
    ShaderDebugDraw::Init();
    ShaderDebugDraw::SetEnabled(true);
    ShaderDebugDraw::SetLineWidth(4.0f);

    // World == NDC (identity VP). z inside [0, 1] — Vulkan clips z outside.
    ShaderDebugDraw::DrawLine(glm::vec3(-0.8f, 0.0f, 0.5f), glm::vec3(0.8f, 0.0f, 0.5f),
                              glm::vec3(1.0f, 0.0f, 0.0f));
    ShaderDebugDraw::DrawAABB(glm::vec3(-0.5f, -0.5f, 0.1f), glm::vec3(0.5f, 0.5f, 0.9f),
                              glm::vec3(1.0f, 1.0f, 0.0f));
    ShaderDebugDraw::BeginFrame(); // uploads the CPU pushes into the channels

    auto debugPass = Ref<ShaderDebugDrawPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    debugPass->Init(initSpec);
    ASSERT_TRUE(debugPass->IsReadyForExecution())
        << "DebugDrawPrimitives.glsl must compile through shaderc (V12: no vertex buffer)";
    debugPass->SetEnabled(true);
    debugPass->SetCameraState(glm::mat4(1.0f), glm::mat4(1.0f));

    // Scene FB with depth: the pass depth-TESTS (LessOrEqual, no write)
    // against the producer's cleared 1.0.
    FramebufferSpecification sceneSpec;
    sceneSpec.Width = kSize;
    sceneSpec.Height = kSize;
    sceneSpec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::Depth };
    Ref<Framebuffer> sceneFramebuffer = Framebuffer::Create(sceneSpec);
    ASSERT_TRUE(sceneFramebuffer);

    RenderGraph graph;
    graph.SetTransientMaterializationEnabled(true);
    auto& blackboard = graph.GetBlackboard();

    RGResourceDesc sceneDesc;
    sceneDesc.Kind = RGResourceHandle::Kind::Framebuffer;
    sceneDesc.Format = RGResourceFormat::RGBA8UNorm;
    sceneDesc.Width = kSize;
    sceneDesc.Height = kSize;
    blackboard.Scene.SceneColor =
        graph.DeclareTransientFramebuffer(ResourceNames::SceneColor, sceneDesc, sceneFramebuffer);

    auto producer = Ref<PatternProducerPass>::Create(
        patternTexture, blitShader, std::string(ResourceNames::SceneColor),
        std::string(ResourceNames::SceneColorTexture),
        [](FrameBlackboard& board) -> RGFramebufferHandle&
        { return board.Scene.SceneColor; });
    producer->ClearTargetFirst = true; // depth -> 1.0 at scope open

    graph.AddNode(producer);
    graph.AddNode(debugPass);
    graph.SetFinalPass("ShaderDebugDrawPass");
    graph.BuildFrameGraph();

    SubmitFrame(
        [&]()
        {
            graph.Execute();

            RHI::Barrier toSampled{};
            toSampled.Resource = sceneFramebuffer->GetColorAttachmentHandle(0);
            toSampled.Before = RHI::Access::ColorAttachmentWrite;
            toSampled.After = RHI::Access::ShaderSampleRead;
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
        });

    EXPECT_TRUE(producer->DidDraw);
    EXPECT_TRUE(debugPass->GetTarget()) << "the pass early-returned";
    for (const auto& failure : graph.GetResolveFailures())
    {
        ADD_FAILURE() << "ShaderDebugDraw resolve failure: pass='" << failure.PassName.ToView() << "' reason='"
                      << failure.Reason.ToView() << "' x" << failure.Count;
    }
    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 8u)
        << "producer + one indirect draw per channel (empty channels draw with instanceCount 0)";
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);

    // --- pixels: the primitives must reach the viewport ---------------------
    TArray64<u8> rendered;
    auto* vkScene = static_cast<VulkanFramebuffer*>(sceneFramebuffer.Raw());
    ASSERT_TRUE(vkScene->GetColorAttachmentImage(0)->GetData(rendered, 0));
    ASSERT_EQ(rendered.Num(), static_cast<sizet>(kSize) * kSize * 4);

    const u32 redCount = CountHuePixels(rendered, kSize, glm::vec3(1.0f, 0.0f, 0.0f));
    const u32 yellowCount = CountHuePixels(rendered, kSize, glm::vec3(1.0f, 1.0f, 0.0f));
    // The line spans ~102 px at width 4 (~400 px); the AABB's on-screen edges
    // cover well over 500. Floors sit far below so anti-aliasing/overlap
    // slack cannot flake, far above noise (the pattern is black).
    EXPECT_GE(redCount, 100u) << "the pushed line must reach the viewport";
    EXPECT_GE(yellowCount, 150u) << "the pushed AABB must reach the viewport";

    // --- the stats ring: copied THIS frame, read NEXT frame -----------------
    // The pass staged the seven 32-byte header copies into DeviceToHost
    // buffers during Execute; the submit fence has signalled, so BeginFrame's
    // ReadbackStats memcpy off the persistent mappings sees them. BeginFrame runs
    // inside a frame bracket, as RenderPipeline calls it in production: it also
    // stages the previous frame's late-push headers (#1643), a barrier and a copy
    // that Vulkan can only record inside a recording.
    SubmitFrame([]()
                { ShaderDebugDraw::BeginFrame(); });
    const auto& stats = ShaderDebugDraw::GetStats();
    EXPECT_TRUE(stats.StatsValid);
    const auto channelIndex = [](ShaderDebugDrawPrimitive primitive)
    { return static_cast<sizet>(std::to_underlying(primitive)); };
    const auto& lineStats = stats.Channels[channelIndex(ShaderDebugDrawPrimitive::Line)];
    EXPECT_EQ(lineStats.Drawn, 1u) << "the line channel header's InstanceCount round-tripped the ring";
    EXPECT_EQ(lineStats.Requested, 1u);
    EXPECT_EQ(lineStats.CpuPushes, 1u);
    const auto& aabbStats = stats.Channels[channelIndex(ShaderDebugDrawPrimitive::AABB)];
    EXPECT_EQ(aabbStats.Drawn, 1u);
    EXPECT_EQ(aabbStats.Requested, 1u);
    for (const auto primitive : { ShaderDebugDrawPrimitive::Circle, ShaderDebugDrawPrimitive::Rectangle,
                                  ShaderDebugDrawPrimitive::Box, ShaderDebugDrawPrimitive::Cone,
                                  ShaderDebugDrawPrimitive::Sphere })
    {
        EXPECT_EQ(stats.Channels[channelIndex(primitive)].Drawn, 0u)
            << "untouched channel " << static_cast<int>(std::to_underlying(primitive)) << " must read back empty";
    }

    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore)
        << "DrawArraysIndirect + the CreateBufferHandle/AllocateBufferStorage/CopyBufferSubData/"
           "ReadBufferSubData ring must be real, not stubs";

    // Device-lifetime statics die before the fixture tears the device down
    // (the fog tenant's placeholder discipline). Shutdown() also routes the
    // staging buffers through DeleteBuffer -> deferred reclaim.
    vkDeviceWaitIdle(m_Device->GetDevice());
    ShaderDebugDraw::Shutdown();
}

// =============================================================================
// Foliage (#691, first half): the V8 TWO-STREAM instance pull.
//
// FoliageRenderer::Render itself cannot run headless — it dereferences
// Renderer3D statics that only Renderer3D::Init creates (GetFoliageUBO /
// GetModelInstanceBuffer are null Refs here), so this tenant drives the EXACT
// draw shape the renderer emits, byte-for-byte: the same VAO construction
// (BuildQuadGeometry's 20-byte quad stream 0 + UploadInstances'
// AddInstanceBuffer 48-byte stream 1), the REAL Foliage_Instance.glsl, and
// DrawIndexedInstanced(vao, 6, 3). On Vulkan the two streams ride the
// reserved pull pair — stream 0 on SSBO 57 by gl_VertexIndex, stream 1 on
// SSBO 63 by gl_InstanceIndex (A3's "bones are just the first tenant") — so
// three instances at known positions/tints pin per-vertex AND per-instance
// lanes at once: any stride/offset slip moves or recolours a card.
//
// Deterministic shading: zero-intensity light (lightDir must still be
// non-degenerate — normalize(vec3(0)) is NaN), wind UBO zeroed (windEnabled
// false + legacy strength 0), distance fade far -> every card is exactly
// ambient = 0.3 * tint * white.
//
// The other three V8 consumers (Foliage_Depth / _Instance_GBuffer /
// _Impostor) carry byte-identical pull branches; their PSO-level exercise
// needs depth-only / G-Buffer / impostor-atlas scaffolding better paid for
// by items 10-11, so this tenant pins them at compile level (shaderc Ready).
// =============================================================================
TEST_F(VulkanPassSuite, FoliageInstancePullDrawsThreeTintedCards)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    auto foliageShader = Shader::Create("assets/shaders/Foliage_Instance.glsl");
    ASSERT_TRUE(foliageShader);
    ASSERT_EQ(foliageShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    for (const char* sibling : { "assets/shaders/Foliage_Depth.glsl", "assets/shaders/Foliage_Instance_GBuffer.glsl",
                                 "assets/shaders/Foliage_Impostor.glsl", "assets/shaders/Foliage_Impostor_GBuffer.glsl",
                                 "assets/shaders/Foliage_Impostor_DepthNormal.glsl" })
    {
        auto shader = Shader::Create(sibling);
        ASSERT_TRUE(shader);
        EXPECT_EQ(shader->GetCompilationStatus(), ShaderCompilationStatus::Ready)
            << sibling << " must compile through shaderc (V8 pull branch)";
    }

    // --- the FoliageRenderer VAO shape, verbatim ----------------------------
    // Stream 0 is the engine's 32-byte Vertex since issue #1233: one geometry
    // layout serves the card AND a layer's authored plant mesh, so every
    // foliage program has a single vertex stage instead of a card variant and a
    // mesh variant per pass. The pull branch reads it at stride 8 floats, which
    // is exactly what this test exercises — a stride that disagrees with the
    // shader reads garbage positions and draws nothing where the cards belong.
    const Vertex quadVertices[] = {
        { { -0.5f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f } }, // bottom-left
        { { 0.5f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f } },  // bottom-right
        { { 0.5f, 1.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 1.0f } },  // top-right
        { { -0.5f, 1.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 1.0f } }, // top-left
    };
    u32 quadIndices[] = { 0u, 1u, 2u, 2u, 3u, 0u };
    auto vao = VertexArray::Create();
    auto quadVB = VertexBuffer::Create(quadVertices, static_cast<u32>(sizeof(quadVertices)));
    quadVB->SetLayout(Vertex::GetLayout());
    vao->AddVertexBuffer(quadVB);
    vao->SetIndexBuffer(IndexBuffer::Create(quadIndices, 6));

    // Three instances: red / green / blue cards at x -0.6 / 0 / +0.6, scale
    // 0.5, height 1, fade 1, cutoff 0.5. Identity VP + identity u_Model =>
    // card i spans x = pos.x +- 0.25, y = pos.y .. pos.y + 0.5 in NDC.
    struct FoliageInstance
    {
        glm::vec4 PositionScale;
        glm::vec4 RotationHeight;
        glm::vec4 ColorAlpha;
    };
    static_assert(sizeof(FoliageInstance) == 48, "V8 instance stride is 48 bytes");
    // Reverse the source links and poison the culling positions. Reading
    // either the compacted index or the VBO pose now fails the colour probes.
    const std::array<FoliageInstance, 3> instances{
        FoliageInstance{ { 9.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f, 1.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 2.0f } },
        FoliageInstance{ { 9.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f, 1.0f, 0.0f }, { 0.0f, 1.0f, 0.0f, 1.0f } },
        FoliageInstance{ { 9.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f, 0.0f } },
    };
    auto instanceVB = VertexBuffer::Create(static_cast<u32>(sizeof(instances)));
    instanceVB->SetLayout({ { ShaderDataType::Float4, "a_PositionScale" },
                            { ShaderDataType::Float4, "a_RotationHeight" },
                            { ShaderDataType::Float4, "a_ColorAlpha" } });
    instanceVB->SetData({ instances.data(), static_cast<u32>(sizeof(instances)) });
    vao->AddInstanceBuffer(instanceVB);

    // --- every binding the shader declares ----------------------------------
    ShaderBindingLayout::CameraUBO cameraData{};
    cameraData.ViewProjection = glm::mat4(1.0f);
    cameraData.View = glm::mat4(1.0f);
    cameraData.Projection = glm::mat4(1.0f);
    cameraData.Position = glm::vec3(0.0f);
    cameraData.PrevViewProjection = glm::mat4(1.0f);
    cameraData.RenderOrigin = glm::vec3(0.0f);
    auto cameraUbo = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());

    // The light list the foliage fragment reads (binding 5), with no lights
    // in it. The whole block the shader declares: the five-vec4 stand-in this
    // test used to bind is from before the shader read the shared light list,
    // and a buffer shorter than the block is refused by the uniform block
    // contract (issue #1330) and logged as an error.
    auto lightBlock = std::make_unique<ShaderBindingLayout::MultiLightUBO>();
    std::memset(lightBlock.get(), 0, sizeof(ShaderBindingLayout::MultiLightUBO));
    lightBlock->MaxLights = static_cast<i32>(ShaderBindingLayout::MultiLightUBO::MAX_LIGHTS);
    auto lightUbo = UniformBuffer::Create(ShaderBindingLayout::MultiLightUBO::GetSize(), ShaderBindingLayout::UBO_MULTI_LIGHTS);
    lightUbo->SetData(lightBlock.get(), ShaderBindingLayout::MultiLightUBO::GetSize());

    ShaderBindingLayout::FoliageUBO foliageData{};
    foliageData.Time = 0.0f;
    foliageData.WindStrength = 0.0f; // legacy sine path contributes zero displacement
    foliageData.WindSpeed = 0.0f;
    foliageData.ViewDistance = 100.0f; // cards sit ~0.7 from the origin camera
    foliageData.FadeStart = 50.0f;     // => fadeFactor exactly 1
    foliageData.AlphaCutoff = 0.5f;
    foliageData.BaseColor = glm::vec4(0.0f);
    // MeshParams zero = this layer has no authored mesh, so the hand-over
    // coverage is 0 everywhere and the card owns every pixel — the pre-#1233
    // behaviour this test pins.
    foliageData.MeshParams = glm::vec4(0.0f);
    foliageData.MeshViewPos = glm::vec4(0.0f);
    auto foliageUbo = UniformBuffer::Create(ShaderBindingLayout::FoliageUBO::GetSize(),
                                            ShaderBindingLayout::UBO_FOLIAGE);
    foliageUbo->SetData(&foliageData, ShaderBindingLayout::FoliageUBO::GetSize());

    // WindSampling's UBO (uniform binding 15 — disjoint from the SSBO 15
    // below, amendment (29)): all zeros => windEnabled() false.
    const std::array<glm::vec4, 4> windZeros{};
    auto windUbo = UniformBuffer::Create(sizeof(windZeros), 15);
    windUbo->SetData(windZeros.data(), sizeof(windZeros));

    const GPUScenePlantParent parent{};
    auto parentBuffer = StorageBuffer::Create(sizeof(parent), 16);
    parentBuffer->SetData(&parent, sizeof(parent));
    parentBuffer->Bind();
    // 12 header words, one group (8), three membership words, three records.
    std::array<u32, 23 + 3 * sizeof(GPUScenePlant) / sizeof(u32)> table{};
    table[0] = 1u;
    table[1] = 3u;
    table[2] = 8u;
    for (u32 slot = 0; slot < 3u; ++slot)
    {
        GPUScenePlant plant{};
        plant.PositionScale = { (1.0f - static_cast<f32>(slot)) * 0.6f, -0.25f, 0.5f, 0.5f };
        plant.PreviousPositionScale = plant.PositionScale;
        plant.RotationHeight = { 0.0f, 1.0f, 0.0f, 1.0f };
        plant.Identity.x = slot + 1u;
        std::memcpy(table.data() + 23u + slot * 16u, &plant, sizeof(plant));
    }
    auto plantBuffer = StorageBuffer::Create(sizeof(table), 19);
    plantBuffer->SetData(table.data(), sizeof(table));
    plantBuffer->Bind();

    auto whiteTexture = MakeSolidTexture(4, 255, 255, 255, 255);
    ASSERT_TRUE(whiteTexture);
    // WindSampling's sampler3D u_WindField (binding 29): never sampled with
    // the zeroed UBO, but stage a REAL 3D descriptor so the baked slot's
    // dimensionality matches the declaration.
    Texture3DSpecification windFieldSpec;
    windFieldSpec.Width = 2;
    windFieldSpec.Height = 2;
    windFieldSpec.Depth = 2;
    windFieldSpec.Format = Texture3DFormat::RGBA8;
    auto windField = Texture3D::Create(windFieldSpec);
    ASSERT_TRUE(windField);

    FramebufferSpecification sceneSpec;
    sceneSpec.Width = kSize;
    sceneSpec.Height = kSize;
    sceneSpec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::Depth };
    Ref<Framebuffer> sceneFramebuffer = Framebuffer::Create(sceneSpec);
    ASSERT_TRUE(sceneFramebuffer);

    const auto drawCards = [&]()
    {
        sceneFramebuffer->Bind();
        RenderCommand::SetViewport(0, 0, kSize, kSize);
        RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
        RenderCommand::Clear();
        RenderCommand::SetDepthTest(true);
        RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
        RenderCommand::SetDepthMask(true);
        RenderCommand::SetBlendState(false);
        RenderCommand::DisableCulling();

        foliageShader->Bind();
        RenderCommand::BindTexture(ShaderBindingLayout::TEX_DIFFUSE, whiteTexture->GetRHIHandle());
        RenderCommand::BindTexture(29, windField->GetRHIHandle());

        vao->Bind();
        RenderCommand::DrawIndexedInstanced(vao, 6, 3);

        RHI::Barrier toSampled{};
        toSampled.Resource = sceneFramebuffer->GetColorAttachmentHandle(0);
        toSampled.Before = RHI::Access::ColorAttachmentWrite;
        toSampled.After = RHI::Access::ShaderSampleRead;
        api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
    };
    SubmitFrame(drawCards);

    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 1u);
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);

    TArray64<u8> rendered;
    auto* vkScene = static_cast<VulkanFramebuffer*>(sceneFramebuffer.Raw());
    ASSERT_TRUE(vkScene->GetColorAttachmentImage(0)->GetData(rendered, 0));
    ASSERT_EQ(rendered.Num(), static_cast<sizet>(kSize) * kSize * 4);

    const auto px = [&](u32 x, u32 y)
    {
        const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
        return std::array<int, 3>{ rendered[i], rendered[i + 1], rendered[i + 2] };
    };

    // ambient = 0.03 * tint * white => 8 on the tinted channel. Cards span
    // y NDC -0.25..0.25 (row 64 covered under either y orientation); centres
    // x = 25 / 64 / 103.
    //
    // 8, NOT the 76 this asserted until #1246 ran it. #1234 replaced
    // Foliage_Instance.glsl's flat `albedo * 0.3` ambient with image-based
    // ambient, whose no-environment fallback is calculateSimpleAmbient —
    // `vec3(0.03) * albedo`, the same rung Terrain_PBR and the deferred ladder
    // use. This fixture binds no IBL trio, so u_LeafIds.y is 0 and that
    // fallback is the branch under test. The shader is behaving as #1234
    // designed it; only this expectation was left behind.
    //
    // Worth knowing WHY it survived: VulkanPassSuite needs a real Vulkan
    // device, and CI has none (the self-hosted box cannot — RADV has no
    // descriptor heap), so this suite is skipped there. A green PR says
    // nothing about it. It is only ever caught by someone running the suite
    // locally on NVIDIA.
    //
    // The TINT is what this test is about, and 8-against-0 still separates the
    // three channels well outside the +/-3 tolerance, so the contract it
    // guards is unchanged — only its brightness moved.
    const auto red = px(25, 64);
    EXPECT_NEAR(red[0], 8, 3) << "instance 0 tint (stream-1 lane 8..10 at instance stride 12 floats)";
    EXPECT_NEAR(red[1], 0, 3);
    EXPECT_NEAR(red[2], 0, 3);
    const auto green = px(64, 64);
    EXPECT_NEAR(green[0], 0, 3);
    EXPECT_NEAR(green[1], 8, 3) << "instance 1 tint";
    EXPECT_NEAR(green[2], 0, 3);
    const auto blue = px(103, 64);
    EXPECT_NEAR(blue[0], 0, 3);
    EXPECT_NEAR(blue[1], 0, 3);
    EXPECT_NEAR(blue[2], 8, 3) << "instance 2 tint";
    const auto background = px(5, 120);
    EXPECT_EQ(background[0], 0) << "uncovered pixels keep the clear";
    EXPECT_EQ(background[1], 0);
    EXPECT_EQ(background[2], 0);

    // With no groups BuildLayer refuses compaction but must still supply
    // a raster binding. Reverse the colours on screen so replaying the old
    // table or retaining the old framebuffer cannot satisfy these probes.
    FoliageGPUCuller culler;
    FoliageGPUCuller::LayerResources refused;
    FoliageInstanceRegistry empty;
    ASSERT_FALSE(culler.BuildLayer(refused, empty, 0u, 3u, {}));
    ASSERT_FALSE(refused.IsValid());
    ASSERT_TRUE(refused.LayerBuffer);
    auto rows = instances;
    for (u32 i = 0; i < 3u; ++i)
        rows[i].PositionScale = { (1.0f - static_cast<f32>(i)) * 0.6f, -0.25f, 0.5f, 0.5f };
    instanceVB->SetData({ rows.data(), static_cast<u32>(sizeof(rows)) });
    RenderCommand::BindStorageBuffer(19u, refused.LayerBuffer->GetRHIHandle());
    SubmitFrame(drawCards);
    ASSERT_TRUE(vkScene->GetColorAttachmentImage(0)->GetData(rendered, 0));
    ASSERT_EQ(rendered.Num(), static_cast<sizet>(kSize) * kSize * 4);
    EXPECT_NEAR(px(25, 64)[2], 8, 3);
    EXPECT_NEAR(px(64, 64)[1], 8, 3);
    EXPECT_NEAR(px(103, 64)[0], 8, 3);

    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore);
}

// =============================================================================
// GROOM STRAND (#1246): the worked example §10 of testing-architecture.md
// points at, and the reason this suite exists.
//
// #1246's strand pass rendered NOTHING on Vulkan: the draw was recorded, the
// vertex pull was right, the UBO was right, zero errors, zero validation
// warnings — and not one pixel changed. The cause was a missing `abs()` on
// `projection[1][1]` in GroomStrandCommon.glsl. Vulkan's clip space has +Y
// down, so the engine uploads a projection whose [1][1] is NEGATIVE there;
// without the abs() every strand got a negative half-width, the widened alpha
// clamped to zero and the alpha test discarded every fragment. On OpenGL the
// element is positive and the abs() is a no-op, so no OpenGL test — golden,
// property, scene-level or otherwise — could ever see it. Finding it took a
// two-run live shader bisect.
//
// THE CONTRACT, deliberately not "it looks like hair": the coat covers a
// NONZERO number of pixels, and pushing it behind an opaque depth prefill
// takes them away. Both halves are needed. Coverage alone is satisfied by a
// pass that draws one enormous wrong ribbon; the occlusion half pins that what
// was drawn sits where the strands are and composes through the ordinary depth
// test, which is #1246's acceptance criterion 2.
//
// AND THE SEAM'S ANSWER IS ASSERTED OUTRIGHT, per §9. The test is only
// meaningful if the uploaded projection really is y-flipped here — if
// AdjustProjectionForBackend regressed to identity, a green result would mean
// "the abs() was not needed", which is the wrong answer arrived at honestly.
// So the sign is checked before a single pixel is.
// =============================================================================
TEST_F(VulkanPassSuite, GroomStrandCoatCoversPixelsUnderTheVulkanClipConvention)
{
    constexpr u32 kSize = 256;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    // --- the coat -----------------------------------------------------------
    // A generated scalp rather than a committed asset: no project mount and no
    // asset registry, so this tenant needs nothing the device does not already
    // give it.
    //
    // EDITOR SCALE, NOT ANATOMICAL SCALE, and for the reason
    // GroomStrandVisualEvidenceTest gives for its own groom: at the real 70 um
    // of a human hair every ribbon is ~0.02 px wide, the OpaqueRibbon tier's
    // compensating alpha lands near 0.04 and the 0.5 cutoff discards the whole
    // coat — which is a true fact about hair, measured properly by
    // GroomCoveragePropertyTests, and useless as a coverage signal here. The
    // groom below is that test's radius-1 coat with the widths opened up until
    // the ribbons are genuinely multi-pixel at THIS tenant's 256 px viewport:
    // half-width in pixels is radius * |proj[1][1]| * height/2 / w, so
    // 0.025 * 2.414 * 128 / 5 is about 1.5 px at the root, and the widened
    // alpha clears the 0.5 cutoff instead of sitting just under it. The defect
    // this pins is a SIGN, not a magnitude: a negative pixels-per-unit clamps a
    // thick ribbon to zero width exactly as it clamps a thin one.
    auto coat = OloEngine::Tests::GroomStrandFixture::MakeScalp(256u, 8u, /*skullRadius*/ 1.0f,
                                                                /*strandLength*/ 1.1f,
                                                                /*rootDiameter*/ 0.05f);
    ASSERT_TRUE(coat.Groom) << "scalp generation failed: " << coat.FailureReason;

    GroomStrandRequest request;
    request.Groom = coat.Groom;
    request.Handle = 0x1246u;
    // Negative control for the draw source. The extraction input is far
    // outside the frustum. Only the resolved identity link covers pixels.
    request.Transform[3].x = 100.0f;
    request.DrawLink = 0u;
    request.Color = glm::vec3(0.9f, 0.8f, 0.7f);
    request.RampFloor = 1.0f; // flat colour: the ramp is not what is under test
    request.AlphaCutoff = 0.5f;
    // OpaqueRibbon, not StochasticAlpha: the stochastic tier's hash makes
    // coverage a distribution, and a coverage assertion should not also be a
    // statistics assertion. The seam falls back to this anyway with no temporal
    // resolve running (GroomCompositionFallbackReason).
    request.RequestedMode = GroomCompositionMode::OpaqueRibbon;
    request.EntityID = 7;

    // --- the camera, through the production seam ----------------------------
    // The coat is a unit hemisphere with 1.1-long strands falling off it, so a
    // camera 5 out on +Z at 45 degrees frames all of it with margin.
    const glm::vec3 eye(0.0f, 0.4f, 5.0f);
    const glm::mat4 view = glm::lookAt(eye, glm::vec3(0.0f, 0.2f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    const glm::mat4 glProjection = glm::perspective(glm::radians(45.0f), 1.0f, 0.05f, 100.0f);
    const glm::mat4 rasterProjection = RHI::AdjustProjectionForBackend(glProjection);

    // §9's "pin the seam's answers absolutely". Everything below is only
    // evidence about #1246 if the uploaded matrix really carries the flip.
    ASSERT_GT(glProjection[1][1], 0.0f) << "the GL-convention source projection must be positive";
    ASSERT_LT(rasterProjection[1][1], 0.0f)
        << "the Vulkan rasterizer projection must have a NEGATIVE [1][1] (y-down clip space) — without "
           "that this test cannot distinguish the missing abs() from a correct shader";
    ASSERT_FLOAT_EQ(RHI::WindowSpaceFrontFaceSign(), -1.0f)
        << "the projection seam is not in its Vulkan configuration";

    ShaderBindingLayout::CameraUBO cameraData{};
    cameraData.ViewProjection = rasterProjection * view;
    cameraData.View = view;
    cameraData.Projection = rasterProjection;
    cameraData.Position = eye;
    cameraData.PrevViewProjection = cameraData.ViewProjection;
    cameraData.RenderOrigin = glm::vec3(0.0f);
    auto cameraUbo =
        UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    ASSERT_TRUE(cameraUbo);

    // The production SceneColor attachment SHAPE (five colour targets plus
    // depth — GroomRenderPass::Execute calls SetDrawBuffers({0..4}) and writing
    // a subset would leave the others undefined), with attachment 0 as RGBA8 so
    // the coverage count is read back from bytes rather than halves.
    FramebufferSpecification sceneSpec;
    sceneSpec.Width = kSize;
    sceneSpec.Height = kSize;
    sceneSpec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::RED_INTEGER,
                              FramebufferTextureFormat::RG16F, FramebufferTextureFormat::RG16F,
                              FramebufferTextureFormat::RGBA16F, FramebufferTextureFormat::Depth };

    // The coat is rendered TWICE into two identical targets: once alone, once
    // with an opaque depth prefill in front of it. Two runs of one pass rather
    // than a golden file, because the contract is a RELATION between the two
    // frames and neither number alone means anything.
    const auto renderCoat = [&](bool occluded, u32& outCoveredPixels, GroomRenderStats& outStats)
    {
        Ref<Framebuffer> sceneFramebuffer = Framebuffer::Create(sceneSpec);
        ASSERT_TRUE(sceneFramebuffer);

        auto groomPass = Ref<GroomRenderPass>::Create();
        groomPass->Init(sceneSpec);

        groomPass->SetRequests(std::span<const GroomStrandRequest>(&request, 1));
        const GPUSceneDrawLink link{ .m_InstanceKey = { .m_Geometry = { .m_Kind = GPUSceneGeometryKind::Curves } }, .m_Resolved = true };
        GroomFrameState frameState;
        frameState.DrawLinks = { &link, 1 };
        frameState.FrameIndex = 1u;
        frameState.TemporalResolveActive = false;
        frameState.OITTargetsAvailable = false;
        groomPass->SetFrameState(frameState);

        RenderGraph graph;
        graph.SetTransientMaterializationEnabled(true);
        auto& blackboard = graph.GetBlackboard();

        RGResourceDesc sceneDesc;
        sceneDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        sceneDesc.Format = RGResourceFormat::RGBA8UNorm;
        sceneDesc.Width = kSize;
        sceneDesc.Height = kSize;
        blackboard.Scene.SceneColor =
            graph.DeclareTransientFramebuffer(ResourceNames::SceneColor, sceneDesc, sceneFramebuffer);

        graph.AddNode(groomPass);
        graph.SetFinalPass("GroomRenderPass");
        graph.BuildFrameGraph();

        SubmitFrame(
            [&]()
            {
                // Black scene colour and a cleared depth buffer: every non-black
                // pixel afterwards is the coat and nothing else. The occluded run
                // clears depth to the NEAR value instead, which is what an opaque
                // surface directly in front of the camera would have left there —
                // the depth test is the mechanism under test, not the geometry
                // that produced the depth.
                sceneFramebuffer->Bind();
                RenderCommand::SetViewport(0, 0, kSize, kSize);
                RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
                RenderCommand::SetDepthMask(true);
                RenderCommand::SetClearDepth(occluded ? 0.0f : 1.0f);
                RenderCommand::Clear();
                RenderCommand::SetClearDepth(1.0f);

                graph.Execute();

                RHI::Barrier toSampled{};
                toSampled.Resource = sceneFramebuffer->GetColorAttachmentHandle(0);
                toSampled.Before = RHI::Access::ColorAttachmentWrite;
                toSampled.After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
            });

        for (const auto& failure : graph.GetResolveFailures())
        {
            ADD_FAILURE() << "GroomRenderPass resolve failure: pass='" << failure.PassName.ToView() << "' reason='"
                          << failure.Reason.ToView() << "' x" << failure.Count;
        }
        EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u) << "a strand draw dropped silently";

        outStats = groomPass->GetStats();

        TArray64<u8> rendered;
        auto* vkScene = static_cast<VulkanFramebuffer*>(sceneFramebuffer.Raw());
        ASSERT_NE(vkScene->GetColorAttachmentImage(0), nullptr);
        ASSERT_TRUE(vkScene->GetColorAttachmentImage(0)->GetData(rendered, 0));
        ASSERT_EQ(rendered.Num(), static_cast<sizet>(kSize) * kSize * 4);

        outCoveredPixels = 0;
        for (sizet i = 0; i + 3 < rendered.Num(); i += 4)
        {
            // Any channel above the black clear. The coat is unlit and flat at
            // RampFloor 1.0, so a covered pixel is far above this floor.
            if (rendered[i] > 8 || rendered[i + 1] > 8 || rendered[i + 2] > 8)
                ++outCoveredPixels;
        }
    };

    cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());
    cameraUbo->Bind();

    u32 visibleCoverage = 0;
    GroomRenderStats visibleStats;
    ASSERT_NO_FATAL_FAILURE(renderCoat(false, visibleCoverage, visibleStats));

    // The pass must think it drew — otherwise a zero coverage below would be
    // "the pass early-returned", a different bug with the same symptom, and the
    // assertion would be pointing at the wrong thing.
    EXPECT_EQ(visibleStats.GroomsDrawn, 1u) << "the groom pass drew nothing at all";
    EXPECT_GT(visibleStats.SegmentsDrawn, 0u);

    // THE #1246 ASSERTION. With the abs() removed from
    // GroomStrandCommon.glsl::oloGroomPixelsPerUnitAtUnitW this is 0, while
    // every counter above still reads healthy — which is exactly what made the
    // original bug a two-run live bisect instead of a test failure.
    EXPECT_GT(visibleCoverage, 0u)
        << "the coat covered NO pixels while the pass reported " << visibleStats.SegmentsDrawn
        << " segments drawn. On Vulkan this is the #1246 shape: check that "
           "oloGroomPixelsPerUnitAtUnitW still takes abs(projection[1][1]) — the uploaded [1][1] is "
        << rasterProjection[1][1] << " here";

    u32 occludedCoverage = 0;
    GroomRenderStats occludedStats;
    ASSERT_NO_FATAL_FAILURE(renderCoat(true, occludedCoverage, occludedStats));
    EXPECT_EQ(occludedStats.GroomsDrawn, 1u) << "the occluded run must still SUBMIT the coat";
    EXPECT_LT(occludedCoverage, visibleCoverage)
        << "an opaque depth prefill in front of the coat did not hide it — the strand pass is not "
           "depth-composing ("
        << occludedCoverage << " covered vs " << visibleCoverage << " unoccluded)";

    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore)
        << "the strand chain fell through to an unimplemented facade stub";
}

// =============================================================================
// GROOM GPU DEFORMATION (#1427): a bound coat moved by the strand vertex shader
// is the coat the CPU rebuild draws — on Vulkan, through the real pass.
//
// The GL half is GroomBindingVisualEvidenceTest.TheGpuDeformedCoatIsThe-
// CpuDeformedCoat; this tenant is the Vulkan half that a headless GL fixture
// cannot reach. What is Vulkan-specific and therefore pinned here:
//
//   * the frame buffer rides SSBO 79 (shared with the terrain VT) and is written
//     as a RECORDED TRANSFER (StorageBufferUsage::StreamCommandOrdered), never
//     a frame-arena snapshot — so the snapshot-refusal counter must not move;
//   * the rest stream's repurposed lanes (root slot, other parameter, end) are
//     PULLED at the same 16-float stride, so a stride or offset slip draws a
//     coat that is nothing like the CPU one;
//   * the SECOND frame refills the cached buffer in place — a refill, not a
//     build. SubmitFrame waits on the frame's fence before it returns, so the
//     first frame's draw has COMPLETED by then: this does not cover a refill
//     while a previous draw is still in flight. The first frame of a pass is
//     a build, not a refill.
//
// THE CONTRACT: the GPU frame and the CPU frame of the same bent pose are the
// same picture, and both differ from the unbound coat by far more than they
// differ from each other (the negative control that makes "the same" mean
// something).
// =============================================================================
TEST_F(VulkanPassSuite, GroomGpuDeformedCoatIsTheCpuDeformedCoat)
{
    constexpr u32 kSize = 256;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();
    const u64 snapshotRefusalsBefore = VulkanStorageBuffer::GetSnapshotRefusedCount();
    const u64 transferRefusalsBefore = VulkanStorageBuffer::GetTransferRefusedCount();

    // --- a coat bound to a hinged grid ---------------------------------------
    using namespace OloEngine::GroomBindingTest;
    GridSurface grid = MakeGrid(8u);
    WeightAsHinge(grid);
    Ref<GroomAsset> groom = MakeCoat(96u, 8u, /*height*/ 0.6f);
    ASSERT_TRUE(groom);
    Ref<GroomBindingAsset> binding;
    GroomBindingBuildStats bindStats;
    std::string reason;
    ASSERT_TRUE(GroomBindingBuilder::Build(*groom, grid.View(2u), "VulkanSuiteBody", GroomBindingBuildSettings{},
                                           binding, bindStats, reason))
        << reason;

    const auto bent = [](f32 degrees)
    {
        const glm::vec3 hinge{ 0.5f, 0.0f, 0.0f };
        glm::mat4 bend = glm::translate(glm::mat4(1.0f), hinge);
        bend = glm::rotate(bend, glm::radians(degrees), glm::vec3(0.0f, 0.0f, 1.0f));
        bend = glm::translate(bend, -hinge);
        return std::vector<glm::mat4>{ glm::mat4(1.0f), bend };
    };
    const auto requestAt = [&](f32 degrees, f32 prevDegrees, bool bound)
    {
        GroomStrandRequest request;
        request.Groom = groom;
        request.Handle = 0x1427u;
        request.Transform = glm::mat4(1.0f);
        request.DrawLink = 0u;
        request.Color = glm::vec3(0.9f, 0.8f, 0.7f);
        request.RampFloor = 1.0f;
        request.AlphaCutoff = 0.5f;
        request.RequestedMode = GroomCompositionMode::OpaqueRibbon;
        request.EntityID = 11;
        // Editor scale, for the reason the scalp tenant above gives: the
        // fixture's 1 mm strands are sub-pixel at this viewport and the opaque
        // tier would discard them.
        request.WidthScale = 24.0f;
        if (bound)
        {
            const auto palette = bent(degrees);
            const auto prevPalette = bent(prevDegrees);
            GroomDeformationInputs inputs;
            inputs.Surface = grid.View(2u);
            inputs.Skinning = grid.Skinning(palette, prevPalette, true);
            inputs.HasHistory = true;
            request.DeformationStats =
                EvaluateGroomRootTransforms(*groom, *binding, inputs, std::nullopt, request.RootTransforms);
            request.Binding = binding;
        }
        return request;
    };

    const glm::vec3 eye(0.5f, 0.55f, 2.4f);
    const glm::mat4 view = glm::lookAt(eye, glm::vec3(0.5f, 0.3f, 0.5f), glm::vec3(0.0f, 1.0f, 0.0f));
    const glm::mat4 rasterProjection =
        RHI::AdjustProjectionForBackend(glm::perspective(glm::radians(45.0f), 1.0f, 0.05f, 100.0f));
    ShaderBindingLayout::CameraUBO cameraData{};
    cameraData.ViewProjection = rasterProjection * view;
    cameraData.View = view;
    cameraData.Projection = rasterProjection;
    cameraData.Position = eye;
    cameraData.PrevViewProjection = cameraData.ViewProjection;
    cameraData.RenderOrigin = glm::vec3(0.0f);
    auto cameraUbo =
        UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    ASSERT_TRUE(cameraUbo);
    cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());
    cameraUbo->Bind();

    FramebufferSpecification sceneSpec;
    sceneSpec.Width = kSize;
    sceneSpec.Height = kSize;
    sceneSpec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::RED_INTEGER,
                              FramebufferTextureFormat::RG16F, FramebufferTextureFormat::RG16F,
                              FramebufferTextureFormat::RGBA16F, FramebufferTextureFormat::Depth };

    // Renders `frames` through ONE pass object — so every frame after the first
    // is a refill of that pass's cached coat — and reads back the last.
    const auto render = [&](const std::vector<GroomStrandRequest>& frames, bool gpu, TArray64<u8>& outPixels,
                            GroomRenderStats& outStats)
    {
        Ref<Framebuffer> sceneFramebuffer = Framebuffer::Create(sceneSpec);
        ASSERT_TRUE(sceneFramebuffer);
        auto groomPass = Ref<GroomRenderPass>::Create();
        groomPass->Init(sceneSpec);
        groomPass->SetGpuDeformationEnabled(gpu);

        for (const GroomStrandRequest& request : frames)
        {
            groomPass->SetRequests(std::span<const GroomStrandRequest>(&request, 1));
            const GPUSceneDrawLink link{ .m_InstanceKey = { .m_Geometry = { .m_Kind = GPUSceneGeometryKind::Curves } }, .m_Resolved = true };
            GroomFrameState frameState;
            frameState.DrawLinks = { &link, 1 };
            frameState.FrameIndex = 1u;
            groomPass->SetFrameState(frameState);

            RenderGraph graph;
            graph.SetTransientMaterializationEnabled(true);
            auto& blackboard = graph.GetBlackboard();
            RGResourceDesc sceneDesc;
            sceneDesc.Kind = RGResourceHandle::Kind::Framebuffer;
            sceneDesc.Format = RGResourceFormat::RGBA8UNorm;
            sceneDesc.Width = kSize;
            sceneDesc.Height = kSize;
            blackboard.Scene.SceneColor =
                graph.DeclareTransientFramebuffer(ResourceNames::SceneColor, sceneDesc, sceneFramebuffer);
            graph.AddNode(groomPass);
            graph.SetFinalPass("GroomRenderPass");
            graph.BuildFrameGraph();

            SubmitFrame(
                [&]()
                {
                    sceneFramebuffer->Bind();
                    RenderCommand::SetViewport(0, 0, kSize, kSize);
                    RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
                    RenderCommand::SetDepthMask(true);
                    RenderCommand::SetClearDepth(1.0f);
                    RenderCommand::Clear();

                    graph.Execute();

                    RHI::Barrier toSampled{};
                    toSampled.Resource = sceneFramebuffer->GetColorAttachmentHandle(0);
                    toSampled.Before = RHI::Access::ColorAttachmentWrite;
                    toSampled.After = RHI::Access::ShaderSampleRead;
                    api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
                });
            for (const auto& failure : graph.GetResolveFailures())
            {
                ADD_FAILURE() << "GroomRenderPass resolve failure: pass='" << failure.PassName.ToView()
                              << "' reason='" << failure.Reason.ToView() << "' x" << failure.Count;
            }
            EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u) << "a strand draw dropped silently";
        }
        outStats = groomPass->GetStats();

        auto* vkScene = static_cast<VulkanFramebuffer*>(sceneFramebuffer.Raw());
        ASSERT_NE(vkScene->GetColorAttachmentImage(0), nullptr);
        ASSERT_TRUE(vkScene->GetColorAttachmentImage(0)->GetData(outPixels, 0));
        ASSERT_EQ(outPixels.Num(), static_cast<sizet>(kSize) * kSize * 4);
    };

    const auto covered = [](const TArray64<u8>& pixels)
    {
        u32 count = 0;
        for (sizet i = 0; i + 3 < pixels.Num(); i += 4)
        {
            count += (pixels[i] > 8 || pixels[i + 1] > 8 || pixels[i + 2] > 8) ? 1u : 0u;
        }
        return count;
    };
    const auto differing = [](const TArray64<u8>& a, const TArray64<u8>& b)
    {
        u32 count = 0;
        for (sizet i = 0; i + 3 < a.Num() && i + 3 < b.Num(); i += 4)
        {
            const int dr = std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i]));
            const int dg = std::abs(static_cast<int>(a[i + 1]) - static_cast<int>(b[i + 1]));
            const int db = std::abs(static_cast<int>(a[i + 2]) - static_cast<int>(b[i + 2]));
            count += (dr > 12 || dg > 12 || db > 12) ? 1u : 0u;
        }
        return count;
    };

    // Two poses, so the GPU run's second frame REFILLS the buffer the first
    // frame's draw read.
    const std::vector<GroomStrandRequest> twoFrames{ requestAt(30.0f, 25.0f, true), requestAt(60.0f, 30.0f, true) };

    TArray64<u8> gpuPixels;
    GroomRenderStats gpuStats;
    ASSERT_NO_FATAL_FAILURE(render(twoFrames, true, gpuPixels, gpuStats));
    TArray64<u8> cpuPixels;
    GroomRenderStats cpuStats;
    ASSERT_NO_FATAL_FAILURE(render(twoFrames, false, cpuPixels, cpuStats));
    TArray64<u8> unboundPixels;
    GroomRenderStats unboundStats;
    ASSERT_NO_FATAL_FAILURE(render({ requestAt(60.0f, 30.0f, false) }, true, unboundPixels, unboundStats));

    EXPECT_EQ(gpuStats.GroomsGpuDeformed, 1u) << "the GPU run fell back to the CPU path";
    EXPECT_EQ(gpuStats.CacheBuilds, 0u) << "the second frame rebuilt the rest stream instead of refilling";
    EXPECT_EQ(cpuStats.GroomsGpuDeformed, 0u) << "the reference run was GPU-deformed";
    EXPECT_EQ(unboundStats.GroomsDeformed, 0u);

    const u32 gpuCovered = covered(gpuPixels);
    const u32 moved = differing(gpuPixels, unboundPixels);
    const u32 mismatch = differing(gpuPixels, cpuPixels);
    std::printf("[vk-groom-gpu-deformation] covered gpu=%u cpu=%u unbound=%u; gpu-vs-cpu %u px, gpu-vs-unbound %u px; "
                "uploaded gpu %llu B, cpu %llu B\n",
                gpuCovered, covered(cpuPixels), covered(unboundPixels), mismatch, moved,
                static_cast<unsigned long long>(gpuStats.DeformedUploadBytes),
                static_cast<unsigned long long>(cpuStats.DeformedUploadBytes));

    EXPECT_GT(gpuCovered, 200u) << "the GPU-deformed coat covered almost nothing";
    EXPECT_GT(moved, 200u) << "the bent pose did not move the GPU-deformed coat off the unbound one";
    EXPECT_LT(mismatch * 20u, moved) << "the GPU-deformed coat is not the CPU-deformed coat on Vulkan";
    EXPECT_LT(gpuStats.DeformedUploadBytes * 8u, cpuStats.DeformedUploadBytes)
        << "the GPU path must send a fraction of what the CPU path re-uploads";

    EXPECT_EQ(VulkanStorageBuffer::GetSnapshotRefusedCount(), snapshotRefusalsBefore)
        << "the frame buffer took a frame-arena snapshot and it was refused; it must be a recorded transfer";
    EXPECT_EQ(VulkanStorageBuffer::GetTransferRefusedCount(), transferRefusalsBefore)
        << "a recorded transfer of the frame buffer was refused, so a draw read stale roots";
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore)
        << "the deformation chain fell through to an unimplemented facade stub";
}

// =============================================================================
// ForwardOverlay (#691, second half): the empty-bucket floor.
//
// The pass is pure bucket replay: its Setup declares nothing when the bucket
// is empty (so the node is unreachable and culled) and its Execute would
// re-dispatch recorded CommandPackets — port-order item 10's machinery
// (CommandDispatch's per-packet draw path, the V1 mesh workhorse, material
// upload). A populated replay is deferred there; what the pass OWNS in the
// graph today is exactly this floor: registered with an empty bucket in
// Deferred mode it must declare nothing, execute nothing, and leave the
// producer's scene untouched — no stubs, no resolve failures. Its narrowing/
// restore half (SetFramebufferDrawAttachments {0,1,2} + RestoreAll) is the
// same mechanism the DeferredLighting and ShaderDebugDraw tenants already
// pin with live draws.
// =============================================================================
TEST_F(VulkanPassSuite, ForwardOverlayEmptyBucketFloorLeavesTheSceneUntouched)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    // Setup gates on the Deferred path (Forward routes overlay draws through
    // SceneRenderPass) — force it and restore.
    auto& settings = Renderer3D::GetRendererSettings();
    const RenderingPath prevPath = settings.Path;
    settings.Path = RenderingPath::Deferred;

    auto patternTexture = MakeSolidTexture(kSize, 200, 40, 90, 255);
    ASSERT_NE(patternTexture, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));

    FramebufferSpecification sceneSpec;
    sceneSpec.Width = kSize;
    sceneSpec.Height = kSize;
    sceneSpec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::Depth };
    Ref<Framebuffer> sceneFramebuffer = Framebuffer::Create(sceneSpec);
    ASSERT_TRUE(sceneFramebuffer);

    RenderGraph graph;
    graph.SetTransientMaterializationEnabled(true);
    auto& blackboard = graph.GetBlackboard();
    // Setup() reads the path from the configuration the blackboard was
    // populated from (issue #1333), not from the global settings; this graph
    // is populated by hand, so the path is set here as well.
    blackboard.Config.Path = RenderingPath::Deferred;

    RGResourceDesc sceneDesc;
    sceneDesc.Kind = RGResourceHandle::Kind::Framebuffer;
    sceneDesc.Format = RGResourceFormat::RGBA8UNorm;
    sceneDesc.Width = kSize;
    sceneDesc.Height = kSize;
    blackboard.Scene.SceneColor =
        graph.DeclareTransientFramebuffer(ResourceNames::SceneColor, sceneDesc, sceneFramebuffer);

    auto producer = Ref<PatternProducerPass>::Create(
        patternTexture, blitShader, std::string(ResourceNames::SceneColor),
        std::string(ResourceNames::SceneColorTexture),
        [](FrameBlackboard& board) -> RGFramebufferHandle&
        { return board.Scene.SceneColor; });

    auto overlay = Ref<ForwardOverlayRenderPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    overlay->Init(initSpec);
    // No commands are submitted to the pass's bucket: the floor's premise.

    graph.AddNode(producer);
    graph.AddNode(overlay);
    // The producer is the final pass: the undeclared overlay node has no
    // edges to reach it by.
    graph.SetFinalPass("TestPatternProducer");
    graph.BuildFrameGraph();

    SubmitFrame(
        [&]()
        {
            graph.Execute();

            RHI::Barrier toSampled{};
            toSampled.Resource = sceneFramebuffer->GetColorAttachmentHandle(0);
            toSampled.Before = RHI::Access::ColorAttachmentWrite;
            toSampled.After = RHI::Access::ShaderSampleRead;
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
        });

    EXPECT_TRUE(producer->DidDraw);
    EXPECT_FALSE(overlay->GetTarget()) << "an empty-bucket overlay must not resolve a target";
    for (const auto& failure : graph.GetResolveFailures())
    {
        ADD_FAILURE() << "ForwardOverlay resolve failure: pass='" << failure.PassName.ToView() << "' reason='"
                      << failure.Reason.ToView() << "' x" << failure.Count;
    }
    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 1u) << "exactly the producer's draw";
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);

    TArray64<u8> rendered;
    auto* vkScene = static_cast<VulkanFramebuffer*>(sceneFramebuffer.Raw());
    ASSERT_TRUE(vkScene->GetColorAttachmentImage(0)->GetData(rendered, 0));
    const sizet centre = ((static_cast<sizet>(64) * kSize) + 64) * 4;
    EXPECT_EQ(rendered[centre + 0], 200) << "the floored overlay must leave the scene untouched";
    EXPECT_EQ(rendered[centre + 1], 40);
    EXPECT_EQ(rendered[centre + 2], 90);

    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore);
    settings.Path = prevPath;
}

// =============================================================================
// Particle (#691), three chains:
//
// (a) CPU CLASSIC through the REAL ParticleRenderPass in the graph: the pass
//     binds the scene FB, sets the LEqual/no-write depth + per-attachment
//     alpha blend state, and runs the render callback — which drives the REAL
//     ParticleBatchRenderer statics end to end (BeginBatch camera, Submit x2,
//     SubmitTrailQuad, EndBatch -> Flush + FlushTrails). On Vulkan that is
//     the V5+V6 two-stream pull (quad @57 by gl_VertexIndex, 96-byte
//     ParticleInstance @63 by gl_InstanceIndex, EntityID int-lane bitcast)
//     for the billboards and the V7 40-byte pull for the trail. Two
//     billboards + one trail quad at known positions/colours probe all
//     three streams' lane math.
//
// (b) WB-OIT: the same batch through OITPreparePass (clears + fallback depth
//     seed — the item-1 tenant's machinery) + ParticleRenderPass in OIT mode:
//     per-attachment split blend (accum additive, revealage
//     Zero/OneMinusSrcColor). Covered pixels accumulate weight > 0 and
//     multiply revealage to alpha = 0.5; uncovered keep the {0 / 1} clears.
//
// (c) GPU INDIRECT: Particle_Billboard_GPU (V5 pull + particle SSBOs 0/1/14)
//     through DrawElementsIndirect — vkCmdDrawIndexedIndirect off a
//     hand-seeded {6, 2, 0, 0, 0} indirect StorageBuffer, the exact
//     RenderGPUBillboards shape. The full GPUParticleSystem sim is
//     DISPROPORTIONATE here, deliberately: its emit/simulate/compact .comp
//     chain drives bare uniforms through the no-op SPIR-V Set* route (the
//     "bare uniforms -> UBO" migration owes it dedicated work), so
//     the hand-seeded buffer pins the indirect-draw entry itself and the
//     sim stays documented debt.
// =============================================================================
TEST_F(VulkanPassSuite, ParticleBillboardsTrailsOitAndGpuIndirectDraw)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    auto patternTexture = MakeSolidTexture(kSize, 16, 16, 16, 255);
    ASSERT_NE(patternTexture, nullptr);
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));

    // Mid-suite the batch renderer's statics are GL currency (Renderer3D::Init
    // owns them): tear that version down first and flag TearDown to re-init
    // it on the restored GL backend — the amendment (34) two-way discipline
    // (a later GL particle test writing through a shut-down InstancePtr is an
    // AV, not a failure message).
    if (Renderer3D::IsInitialized())
    {
        m_ReinitParticleBatchRendererOnTearDown = true;
        ParticleBatchRenderer::Shutdown();
    }
    // The real batch-renderer statics (shaders, quad/instance/trail VBs,
    // camera + params UBOs, white texture) come up on the Vulkan backend.
    ParticleBatchRenderer::Init();

    const Camera identityCamera(glm::mat4(1.0f));
    const auto submitTestParticles = [&](bool withTrail)
    {
        // Identity projection x identity transform => world == NDC;
        // CameraRight/Up from the transform columns = +X/+Y.
        ParticleBatchRenderer::BeginBatch(identityCamera, glm::mat4(1.0f));
        ParticleBatchRenderer::SetTexture(nullptr); // white fallback
        ParticleBatchRenderer::Submit(glm::vec3(-0.5f, 0.0f, 0.0f), 0.5f, 0.0f,
                                      glm::vec4(1.0f, 0.0f, 0.0f, 1.0f), glm::vec4(0.0f, 0.0f, 1.0f, 1.0f), 11,
                                      glm::vec3(-0.5f, 0.0f, 0.0f), 0.5f, 0.0f);
        ParticleBatchRenderer::Submit(glm::vec3(0.5f, 0.0f, 0.0f), 0.5f, 0.0f,
                                      glm::vec4(0.0f, 1.0f, 0.0f, 1.0f), glm::vec4(0.0f, 0.0f, 1.0f, 1.0f), 12,
                                      glm::vec3(0.5f, 0.0f, 0.0f), 0.5f, 0.0f);
        if (withTrail)
        {
            const std::array<glm::vec3, 4> corners{ glm::vec3(-0.2f, -0.15f, 0.0f), glm::vec3(0.2f, -0.15f, 0.0f),
                                                    glm::vec3(0.2f, 0.15f, 0.0f), glm::vec3(-0.2f, 0.15f, 0.0f) };
            const std::array<glm::vec4, 4> colors{ glm::vec4(0.0f, 0.0f, 1.0f, 1.0f), glm::vec4(0.0f, 0.0f, 1.0f, 1.0f),
                                                   glm::vec4(0.0f, 0.0f, 1.0f, 1.0f), glm::vec4(0.0f, 0.0f, 1.0f, 1.0f) };
            const std::array<glm::vec2, 4> uvs{ glm::vec2(0.0f), glm::vec2(1.0f, 0.0f), glm::vec2(1.0f),
                                                glm::vec2(0.0f, 1.0f) };
            ParticleBatchRenderer::SetTrailTexture(nullptr);
            ParticleBatchRenderer::SubmitTrailQuad(corners, colors, uvs, 13);
        }
        ParticleBatchRenderer::EndBatch();
    };

    const auto px = [&](const TArray64<u8>& rgba, u32 x, u32 y)
    {
        const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
        return std::array<int, 3>{ rgba[i], rgba[i + 1], rgba[i + 2] };
    };

    // ---- (a) classic alpha-blended path through the pass -------------------
    {
        FramebufferSpecification sceneSpec;
        sceneSpec.Width = kSize;
        sceneSpec.Height = kSize;
        sceneSpec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::Depth };
        Ref<Framebuffer> sceneFramebuffer = Framebuffer::Create(sceneSpec);
        ASSERT_TRUE(sceneFramebuffer);

        RenderGraph graph;
        graph.SetTransientMaterializationEnabled(true);
        auto& blackboard = graph.GetBlackboard();

        RGResourceDesc sceneDesc;
        sceneDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        sceneDesc.Format = RGResourceFormat::RGBA8UNorm;
        sceneDesc.Width = kSize;
        sceneDesc.Height = kSize;
        blackboard.Scene.SceneColor =
            graph.DeclareTransientFramebuffer(ResourceNames::SceneColor, sceneDesc, sceneFramebuffer);

        auto producer = Ref<PatternProducerPass>::Create(
            patternTexture, blitShader, std::string(ResourceNames::SceneColor),
            std::string(ResourceNames::SceneColorTexture),
            [](FrameBlackboard& board) -> RGFramebufferHandle&
            { return board.Scene.SceneColor; });
        producer->ClearTargetFirst = true; // depth -> 1.0: the LEqual test admits z=0 particles

        auto particlePass = Ref<ParticleRenderPass>::Create();
        FramebufferSpecification initSpec;
        initSpec.Width = kSize;
        initSpec.Height = kSize;
        particlePass->Init(initSpec);
        particlePass->SetRenderCallback([&]()
                                        { submitTestParticles(true); });

        graph.AddNode(producer);
        graph.AddNode(particlePass);
        graph.SetFinalPass("ParticleRenderPass");
        graph.BuildFrameGraph();

        SubmitFrame(
            [&]()
            {
                graph.Execute();

                RHI::Barrier toSampled{};
                toSampled.Resource = sceneFramebuffer->GetColorAttachmentHandle(0);
                toSampled.Before = RHI::Access::ColorAttachmentWrite;
                toSampled.After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
            });

        EXPECT_TRUE(producer->DidDraw);
        EXPECT_TRUE(particlePass->GetTarget()) << "the pass early-returned";
        for (const auto& failure : graph.GetResolveFailures())
        {
            ADD_FAILURE() << "Particle resolve failure: pass='" << failure.PassName.ToView() << "' reason='"
                          << failure.Reason.ToView() << "' x" << failure.Count;
        }
        EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 3u)
            << "producer + billboard flush + trail flush";
        EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);

        TArray64<u8> rendered;
        auto* vkScene = static_cast<VulkanFramebuffer*>(sceneFramebuffer.Raw());
        ASSERT_TRUE(vkScene->GetColorAttachmentImage(0)->GetData(rendered, 0));
        ASSERT_EQ(rendered.Num(), static_cast<sizet>(kSize) * kSize * 4);

        // Billboards: centre +-0.5 NDC, half-size 0.25 => px 16..48 / 80..112,
        // rows 48..80 (y-symmetric — orientation-proof). Trail: x -0.2..0.2.
        const auto red = px(rendered, 32, 64);
        EXPECT_EQ(red[0], 255) << "billboard 0 colour (instance lane 4..7 at stride 24 floats)";
        EXPECT_EQ(red[1], 0);
        EXPECT_EQ(red[2], 0);
        const auto green = px(rendered, 96, 64);
        EXPECT_EQ(green[0], 0);
        EXPECT_EQ(green[1], 255) << "billboard 1 colour";
        EXPECT_EQ(green[2], 0);
        const auto blue = px(rendered, 64, 64);
        EXPECT_EQ(blue[0], 0);
        EXPECT_EQ(blue[1], 0);
        EXPECT_EQ(blue[2], 255) << "trail quad colour (V7 lane 3..6 at stride 10 floats)";
        const auto background = px(rendered, 5, 5);
        EXPECT_EQ(background[0], 16) << "uncovered pixels keep the producer pattern";
    }

    // ---- (b) WB-OIT per-attachment blend variant ---------------------------
    {
        FramebufferSpecification sceneSpec;
        sceneSpec.Width = kSize;
        sceneSpec.Height = kSize;
        sceneSpec.Attachments = { FramebufferTextureFormat::RGBA8 }; // no depth: OITPrepare's fallback clear
        Ref<Framebuffer> sceneFramebuffer = Framebuffer::Create(sceneSpec);
        ASSERT_TRUE(sceneFramebuffer);

        FramebufferSpecification oitSpec;
        oitSpec.Width = kSize;
        oitSpec.Height = kSize;
        oitSpec.Attachments = { RenderGraph::ToFramebufferFormat(kOITAccumFormat), FramebufferTextureFormat::RG16F,
                                FramebufferTextureFormat::Depth };
        Ref<Framebuffer> oitFramebuffer = Framebuffer::Create(oitSpec);
        ASSERT_TRUE(oitFramebuffer);

        RenderGraph graph;
        graph.SetTransientMaterializationEnabled(true);
        auto& blackboard = graph.GetBlackboard();

        RGResourceDesc sceneDesc;
        sceneDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        sceneDesc.Format = RGResourceFormat::RGBA8UNorm;
        sceneDesc.Width = kSize;
        sceneDesc.Height = kSize;
        blackboard.Scene.SceneColor =
            graph.DeclareTransientFramebuffer(ResourceNames::SceneColor, sceneDesc, sceneFramebuffer);

        RGResourceDesc oitDesc;
        oitDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        oitDesc.Width = kSize;
        oitDesc.Height = kSize;
        oitDesc.Attachments = { kOITAccumFormat, RGResourceFormat::RG16Float, RGResourceFormat::Depth24Stencil8 };
        const auto oitHandle = graph.DeclareTransientFramebuffer(ResourceNames::OITBuffer, oitDesc, oitFramebuffer);
        blackboard.OIT.OITBuffer = oitHandle;
        blackboard.OIT.OITAccum = graph.CreateFramebufferAttachmentView(ResourceNames::OITAccum, oitHandle, 0u);
        blackboard.OIT.OITRevealage =
            graph.CreateFramebufferAttachmentView(ResourceNames::OITRevealage, oitHandle, 1u);
        blackboard.OIT.OITDepthAttachment =
            graph.CreateFramebufferDepthAttachmentView(ResourceNames::OITDepthAttachment, oitHandle);

        auto producer = Ref<PatternProducerPass>::Create(
            patternTexture, blitShader, std::string(ResourceNames::SceneColor),
            std::string(ResourceNames::SceneColorTexture),
            [](FrameBlackboard& board) -> RGFramebufferHandle&
            { return board.Scene.SceneColor; });
        producer->TreatAsSideEffecting = true; // the OITPrepare tenant's reachability rule

        auto prepare = Ref<OITPrepareRenderPass>::Create();
        FramebufferSpecification prepareSpec;
        prepareSpec.Width = kSize;
        prepareSpec.Height = kSize;
        prepare->Init(prepareSpec);
        prepare->SetEnabled(true);
        prepare->SetHasContributors(true);

        auto particlePass = Ref<ParticleRenderPass>::Create();
        particlePass->Init(prepareSpec);
        particlePass->SetOITEnabled(true);
        particlePass->SetRenderCallback([&]()
                                        { submitTestParticles(false); });

        graph.AddNode(producer);
        graph.AddNode(prepare);
        graph.AddNode(particlePass);
        graph.SetFinalPass("ParticleRenderPass");
        graph.BuildFrameGraph();

        SubmitFrame(
            [&]()
            {
                graph.Execute();

                std::array<RHI::Barrier, 2> toSampled{};
                toSampled[0].Resource = oitFramebuffer->GetColorAttachmentHandle(0);
                toSampled[0].Before = RHI::Access::ColorAttachmentWrite;
                toSampled[0].After = RHI::Access::ShaderSampleRead;
                toSampled[1].Resource = oitFramebuffer->GetColorAttachmentHandle(1);
                toSampled[1].Before = RHI::Access::ColorAttachmentWrite;
                toSampled[1].After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span<const RHI::Barrier>{ toSampled });
            });

        EXPECT_TRUE(particlePass->GetTarget()) << "the OIT-mode pass early-returned";
        for (const auto& failure : graph.GetResolveFailures())
        {
            ADD_FAILURE() << "Particle OIT resolve failure: pass='" << failure.PassName.ToView() << "' reason='"
                          << failure.Reason.ToView() << "' x" << failure.Count;
        }
        EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);

        TArray64<u8> accumBytes;
        TArray64<u8> revealageBytes;
        auto* vkOit = static_cast<VulkanFramebuffer*>(oitFramebuffer.Raw());
        ASSERT_TRUE(vkOit->GetColorAttachmentImage(0)->GetData(accumBytes, 0));
        ASSERT_TRUE(vkOit->GetColorAttachmentImage(1)->GetData(revealageBytes, 0));
        ASSERT_EQ(accumBytes.Num(), static_cast<sizet>(kSize) * kSize * 16); // RGBA32F, kOITAccumFormat
        ASSERT_EQ(revealageBytes.Num(), static_cast<sizet>(kSize) * kSize * 4);

        const auto accumAt = [&](u32 x, u32 y)
        {
            std::array<f32, 4> texel{};
            std::memcpy(texel.data(), accumBytes.GetData() + (static_cast<sizet>(y) * kSize + x) * sizeof(texel),
                        sizeof(texel));
            return texel;
        };
        const auto revealageAt = [&](u32 x, u32 y)
        {
            const auto* halves = reinterpret_cast<const u16*>(revealageBytes.GetData());
            return HalfToFloat(halves[(static_cast<sizet>(y) * kSize + x) * 2]);
        };

        // Alpha-1 particles: revealage dst *= (1 - 1) => exactly 0 where
        // covered; accum takes colour * weight (weight's magnitude is the
        // OITCommon curve — assert sign/field, not the constant).
        const auto redAccum = accumAt(32, 64);
        EXPECT_GT(redAccum[0], 0.5f) << "covered accum must accumulate red * weight";
        EXPECT_NEAR(redAccum[1], 0.0f, 1e-3f);
        EXPECT_GT(redAccum[3], 0.5f) << "covered accum alpha must accumulate alpha * weight";
        EXPECT_NEAR(revealageAt(32, 64), 0.0f, 1e-3f) << "alpha-1 coverage zeroes revealage";
        const auto greenAccum = accumAt(96, 64);
        EXPECT_GT(greenAccum[1], 0.5f) << "covered accum must accumulate green * weight";
        EXPECT_NEAR(greenAccum[0], 0.0f, 1e-3f);

        EXPECT_NEAR(accumAt(64, 8)[3], 0.0f, 1e-3f) << "uncovered accum keeps the (0,0,0,0) clear";
        EXPECT_NEAR(revealageAt(64, 8), 1.0f, 1e-3f) << "uncovered revealage keeps the 1.0 clear";
    }

    // ---- (c) GPU-driven indirect draw --------------------------------------
    {
        auto gpuShader = Shader::Create("assets/shaders/Particle_Billboard_GPU.glsl");
        ASSERT_TRUE(gpuShader);
        ASSERT_EQ(gpuShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

        // The RenderGPUBillboards VAO shape: unit quad + index buffer, no
        // instance stream (particle data rides the SSBOs).
        const f32 gpuQuad[] = { -0.5f, -0.5f, 0.5f, -0.5f, 0.5f, 0.5f, -0.5f, 0.5f };
        u32 gpuIndices[] = { 0u, 1u, 2u, 2u, 3u, 0u };
        auto gpuVao = VertexArray::Create();
        auto gpuQuadVB = VertexBuffer::Create(gpuQuad, sizeof(gpuQuad));
        gpuQuadVB->SetLayout({ { ShaderDataType::Float2, "a_QuadPos" } });
        gpuVao->AddVertexBuffer(gpuQuadVB);
        gpuVao->SetIndexBuffer(IndexBuffer::Create(gpuIndices, 6));

        struct GpuParticle
        {
            glm::vec4 PositionLifetime;
            glm::vec4 VelocityMaxLifetime;
            glm::vec4 Color;
            glm::vec4 InitialColor;
            glm::vec4 InitialVelocitySize;
            glm::vec4 Misc; // x = initial size, y = rotation, z = alive, w = entityID
        };
        std::array<GpuParticle, 2> particles{};
        particles[0].PositionLifetime = { -0.5f, 0.0f, 0.0f, 1.0f };
        particles[0].InitialVelocitySize = { 0.0f, 0.0f, 0.0f, 0.5f };
        particles[0].Color = { 1.0f, 0.0f, 0.0f, 1.0f };
        particles[0].Misc = { 0.5f, 0.0f, 1.0f, 21.0f };
        particles[1] = particles[0];
        particles[1].PositionLifetime.x = 0.5f;
        particles[1].Color = { 0.0f, 1.0f, 0.0f, 1.0f };
        particles[1].Misc.w = 22.0f;
        auto particleSSBO = StorageBuffer::Create(sizeof(particles), 0);
        particleSSBO->SetData(particles.data(), sizeof(particles));
        particleSSBO->Bind();

        const u32 aliveIndices[2] = { 0u, 1u };
        auto aliveSSBO = StorageBuffer::Create(sizeof(aliveIndices), 1);
        aliveSSBO->SetData(aliveIndices, sizeof(aliveIndices));
        aliveSSBO->Bind();

        struct PrevParticle
        {
            glm::vec4 Position;
            glm::vec4 RotationSize;
        };
        std::array<PrevParticle, 2> prevData{};
        prevData[0].Position = particles[0].PositionLifetime;
        prevData[0].RotationSize = { 0.0f, 0.5f, 0.0f, 0.0f };
        prevData[1].Position = particles[1].PositionLifetime;
        prevData[1].RotationSize = { 0.0f, 0.5f, 0.0f, 0.0f };
        auto prevSSBO = StorageBuffer::Create(sizeof(prevData), 14);
        prevSSBO->SetData(prevData.data(), sizeof(prevData));
        prevSSBO->Bind();

        // Hand-seeded DrawElementsIndirectCommand == VkDrawIndexedIndirectCommand.
        const u32 indirectArgs[8] = { 6u, 2u, 0u, 0u, 0u, 0u, 0u, 0u };
        auto indirectSSBO = StorageBuffer::Create(sizeof(indirectArgs), 30);
        indirectSSBO->SetData(indirectArgs, sizeof(indirectArgs));

        // Camera + particle params: the GPU shader shares the classic camera
        // block layout (engine CameraUBO prefix) and ParticleParams@2.
        ShaderBindingLayout::CameraUBO cameraData{};
        cameraData.ViewProjection = glm::mat4(1.0f);
        cameraData.View = glm::mat4(1.0f);
        cameraData.Projection = glm::mat4(1.0f);
        cameraData.PrevViewProjection = glm::mat4(1.0f);
        auto cameraUbo = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(),
                                               ShaderBindingLayout::UBO_CAMERA);
        cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());

        struct ParticleParamsBlock
        {
            glm::vec3 CameraRight{ 1.0f, 0.0f, 0.0f };
            f32 Pad0 = 0.0f;
            glm::vec3 CameraUp{ 0.0f, 1.0f, 0.0f };
            i32 HasTexture = 0;
            i32 SoftParticlesEnabled = 0;
            f32 SoftParticleDistance = 1.0f;
            f32 NearClip = 0.1f;
            f32 FarClip = 1000.0f;
            glm::vec2 ViewportSize{ static_cast<f32>(kSize), static_cast<f32>(kSize) };
            f32 Pad1[2]{};
        } particleParams;
        auto paramsUbo = UniformBuffer::Create(sizeof(ParticleParamsBlock), 2);
        paramsUbo->SetData(&particleParams, sizeof(particleParams));

        auto whiteTexture = MakeSolidTexture(4, 255, 255, 255, 255);
        ASSERT_TRUE(whiteTexture);

        FramebufferSpecification outSpec;
        outSpec.Width = kSize;
        outSpec.Height = kSize;
        outSpec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::Depth };
        Ref<Framebuffer> outputFramebuffer = Framebuffer::Create(outSpec);
        ASSERT_TRUE(outputFramebuffer);

        SubmitFrame(
            [&]()
            {
                outputFramebuffer->Bind();
                RenderCommand::SetViewport(0, 0, kSize, kSize);
                RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
                RenderCommand::Clear();
                RenderCommand::SetDepthTest(false);
                RenderCommand::SetDepthMask(false);
                RenderCommand::SetBlendState(false);
                RenderCommand::DisableCulling();

                gpuShader->Bind();
                RenderCommand::BindTexture(0, whiteTexture->GetRHIHandle());
                RenderCommand::BindTexture(1, whiteTexture->GetRHIHandle());
                gpuVao->Bind();
                RenderCommand::DrawElementsIndirect(gpuVao, indirectSSBO->GetRHIHandle());

                RHI::Barrier toSampled{};
                toSampled.Resource = outputFramebuffer->GetColorAttachmentHandle(0);
                toSampled.Before = RHI::Access::ColorAttachmentWrite;
                toSampled.After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
            });

        EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 1u) << "the one indirect draw";
        EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);

        TArray64<u8> rendered;
        auto* vkOut = static_cast<VulkanFramebuffer*>(outputFramebuffer.Raw());
        ASSERT_TRUE(vkOut->GetColorAttachmentImage(0)->GetData(rendered, 0));

        const auto red = px(rendered, 32, 64);
        EXPECT_EQ(red[0], 255) << "GPU particle 0 (SSBO-sourced) through vkCmdDrawIndexedIndirect";
        EXPECT_EQ(red[1], 0);
        const auto green = px(rendered, 96, 64);
        EXPECT_EQ(green[1], 255) << "GPU particle 1: the indirect instanceCount drives both instances";
        EXPECT_EQ(green[0], 0);
        const auto background = px(rendered, 64, 5);
        EXPECT_EQ(background[0], 0) << "uncovered pixels keep the clear";
    }

    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore)
        << "DrawElementsIndirect + the pull streams must be real, not stubs";

    // Batch-renderer statics hold Vulkan buffers/shaders — release before the
    // fixture tears the device down.
    vkDeviceWaitIdle(m_Device->GetDevice());
    ParticleBatchRenderer::Shutdown();
}

namespace
{
    // -------------------------------------------------------------------------
    // Decal scaffolding (#691).
    //
    // The packets a decal pass drains are ordinary CommandPackets, but
    // CommandDispatch::DrawDecal reaches for Renderer3D's OWN per-frame objects
    // (GetDecalUBO, the SSBO-15 InstanceBuffer) — and mid-suite those exist and
    // are GL-currency, so the dispatch would bind foreign handles over this
    // fixture's Vulkan ones and there is no setter to re-home them. The pass
    // under test is ExecuteOnGBuffer, whose whole content is the ATTACHMENT-MAP
    // MATRIX (draw-buffer selection + per-attachment colour mask + additive
    // blend on RT2); the dispatch is scaffolding. So the packets carry a
    // FIXTURE dispatch function — same binds, same draw, this fixture's Vulkan
    // buffers — and the pass body runs completely unmodified.
    //
    // CommandDispatchFn is a plain function pointer (no capture), so the
    // scaffolding's state hangs off a file-scope pointer, exactly as
    // CommandDispatch's own s_Data does.
    // -------------------------------------------------------------------------
    struct DecalDispatchScaffold
    {
        Ref<Shader> AlbedoShader;
        Ref<Shader> NormalShader;
        Ref<Shader> RmaShader;
        Ref<Shader> EmissiveShader;
        Ref<StorageBuffer> InstanceSSBO;
        Ref<UniformBuffer> DecalUbo;
        Ref<VertexArray> ProxyVao;
        u32 ProxyIndexCount = 0;
        u32 Draws = 0;

        [[nodiscard]] Ref<Shader> ShaderFor(DrawDecalCommand::DecalMode mode) const
        {
            switch (mode)
            {
                case DrawDecalCommand::DecalMode::Normal:
                    return NormalShader;
                case DrawDecalCommand::DecalMode::RMA:
                    return RmaShader;
                case DrawDecalCommand::DecalMode::Emissive:
                    return EmissiveShader;
                case DrawDecalCommand::DecalMode::Albedo:
                default:
                    return AlbedoShader;
            }
        }
    };
    DecalDispatchScaffold* g_DecalScaffold = nullptr;

    void FixtureDecalDispatch(const void* data, RendererAPI& api)
    {
        const auto* cmd = static_cast<const DrawDecalCommand*>(data);
        if (cmd == nullptr || g_DecalScaffold == nullptr)
        {
            return;
        }
        auto& scaffold = *g_DecalScaffold;
        auto shader = scaffold.ShaderFor(cmd->mode);
        if (!shader || !scaffold.ProxyVao)
        {
            return;
        }
        shader->Bind();

        // SSBO 15 — InstanceBlock_Vertex's u_Model (CommandDispatch's
        // UploadModelInstance, minus the render-origin shift: this fixture
        // renders at the origin).
        InstanceData instance{};
        instance.Transform = cmd->decalTransform;
        instance.Normal = glm::transpose(glm::inverse(cmd->decalTransform));
        instance.PrevTransform = cmd->decalTransform;
        instance.EntityID = cmd->entityID;
        scaffold.InstanceSSBO->SetData(&instance, sizeof(instance));
        scaffold.InstanceSSBO->Bind();

        // UBO 21 — DecalParams (the projection + colour the fragment reads).
        ShaderBindingLayout::DecalUBO decalData{};
        decalData.InverseDecalTransform = cmd->inverseDecalTransform;
        decalData.InverseViewProjection = cmd->inverseViewProjection;
        decalData.DecalColor = cmd->decalColor;
        decalData.DecalParams = cmd->decalParams;
        scaffold.DecalUbo->SetData(&decalData, ShaderBindingLayout::DecalUBO::GetSize());
        api.BindUniformBuffer(ShaderBindingLayout::UBO_DECAL, scaffold.DecalUbo->GetRHIHandle());

        if (cmd->albedoTextureID.IsValid())
            api.BindTexture(ShaderBindingLayout::TEX_USER_0, cmd->albedoTextureID);
        if (cmd->normalTextureID.IsValid())
            api.BindTexture(ShaderBindingLayout::TEX_USER_1, cmd->normalTextureID);
        if (cmd->rmaTextureID.IsValid())
            api.BindTexture(ShaderBindingLayout::TEX_USER_2, cmd->rmaTextureID);

        // Render state: the PRODUCTION application, not a hand-written copy of
        // it (issue #853).
        //
        // This used to set depth / blend / culling by hand and never call
        // SetColorMask at all — so the channel assertions below passed for a
        // reason that did not hold in production. The real path is
        // CommandDispatch::DrawDecal -> ApplyPODRenderState, and the defect the
        // mode matrix has to be able to SEE lives inside ApplyPODRenderState:
        // it issues the GLOBAL SetColorMask, which is the indexed call for
        // every draw buffer, and flattens the per-attachment channel masks
        // ExecuteOnGBuffer installed a moment earlier. A per-draw contract
        // verified through a dispatch function the production path does not use
        // is verifying the setup, not the draw.
        //
        // Everything above this line (shader bind, instance SSBO, decal UBO,
        // texture binds) is still substituted, and that is deliberate: those
        // are Renderer3D-owned statics which, mid-suite, are live OpenGL
        // objects — binding them on the Vulkan device is not a thing this
        // fixture can do. They are also orthogonal to what is under test here.
        CommandDispatch::ApplyPODRenderState(cmd->renderStateIndex, api);
        // The ONE deliberate deviation from production, unchanged from before:
        // production culls FRONT faces because the decal is a closed cube and
        // its far faces are what survives the depth test; this fixture's proxy
        // is a single quad with one winding, so front-face culling would remove
        // it entirely. Culling is orthogonal to the colour-mask contract, and
        // it is applied AFTER the POD state so it overrides it rather than
        // being overridden.
        api.DisableCulling();

        api.BindVertexArrayRaw(scaffold.ProxyVao->GetRHIHandle());
        api.DrawBoundIndexed(RHI::PrimitiveTopology::TriangleList, cmd->indexCount, RHI::IndexType::UInt32, 0u);
        ++scaffold.Draws;
    }

    // A quad in the ENGINE Vertex layout (V1: 32 B {vec3 position, vec3 normal,
    // vec2 uv} => the 8-float pull stride) at a fixed NDC z. The decal tenant
    // wants one WIDER than the projected decal box on purpose — the box
    // discard is what has to carve the footprint out, so a proxy that already
    // matched it would prove nothing; the occlusion tenant wants offset ones.
    Ref<VertexArray> MakeV1Quad(f32 x0, f32 x1, f32 y0, f32 y1, f32 z)
    {
        struct EngineVertex
        {
            glm::vec3 Position;
            glm::vec3 Normal;
            glm::vec2 TexCoord;
        };
        static_assert(sizeof(EngineVertex) == 32, "V1 stride is 32 bytes / 8 floats");
        std::array<EngineVertex, 4> vertices{
            EngineVertex{ { x0, y0, z }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f } },
            EngineVertex{ { x1, y0, z }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f } },
            EngineVertex{ { x1, y1, z }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 1.0f } },
            EngineVertex{ { x0, y1, z }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f } },
        };
        u32 indices[] = { 0u, 1u, 2u, 2u, 3u, 0u };
        auto vao = VertexArray::Create();
        auto vb = VertexBuffer::Create(reinterpret_cast<f32*>(vertices.data()),
                                       static_cast<u32>(sizeof(vertices)));
        vb->SetLayout({ { ShaderDataType::Float3, "a_Position" },
                        { ShaderDataType::Float3, "a_Normal" },
                        { ShaderDataType::Float2, "a_TexCoord" } });
        vao->AddVertexBuffer(vb);
        vao->SetIndexBuffer(IndexBuffer::Create(indices, 6));
        return vao;
    }

    // Submit one decal packet into a pass's own bucket. The bucket allocates
    // through the pass's CommandAllocator, so nothing here needs Renderer3D's
    // per-frame arena.
    void SubmitDecalPacket(DecalRenderPass& pass, const DrawDecalCommand& command)
    {
        PacketMetadata metadata;
        metadata.m_SortKey = DrawKey::CreateOpaque(0, ViewLayerType::ThreeD, 1u, 0u, 0u);
        CommandPacket* packet = pass.GetCommandBucket().Submit(command, metadata);
        ASSERT_NE(packet, nullptr);
        packet->SetCommandType(CommandType::DrawDecal);
        packet->SetDispatchFunction(&FixtureDecalDispatch);
    }
} // namespace

// =============================================================================
// Decal (#691): the ATTACHMENT-MAP MATRIX (ADR item A4).
//
// DecalRenderPass::ExecuteOnGBuffer switches between FIVE draw-attachment maps
// (each 5 entries wide, RHI::NoAttachment for the holes) plus per-attachment
// colour masks plus additive blend on RT2, once per decal MODE, so a decal
// writes only the G-Buffer channels its mode owns and leaves every other one —
// and every non-masked component of its own — exactly as the underlying
// surface left it. That is the contract this tenant pins, and it is the first
// thing on Vulkan to need VK_ATTACHMENT_UNUSED holes in a VkRenderingInfo
// array, per-attachment colourWriteMask, and per-attachment blendEnable all at
// once (the last two also being why VulkanDevice now enables independentBlend
// — without it every pAttachments element must be IDENTICAL and the whole
// facade family is undefined).
//
// Contract shape: "untouched" is asserted BYTE-EXACT and IN-FRAME, by
// comparing footprint texels against texels outside the footprint of the SAME
// attachment. The decal covers only the box's projection, so a leaked write
// separates the two; a clear-vs-clear comparison could not tell a masked write
// from a no-op draw, which is why the targeted RT is asserted to DIFFER in the
// same breath.
//
// Geometry: the projection is depth-driven (screenUV -> depth -> world ->
// decal-local, discard outside [-0.5, 0.5]^3), so with an identity
// inverse-view-projection and a uniform 0.749 depth the world point is
// (u*2-1, v*2-1, 0.498) and a box at translate(0,0,0.5) carves the central
// 64x64 square out of a WIDER proxy quad. One quad, not the production cube:
// coverage exactly once is what the additive emissive mode needs, and it takes
// the front-face-winding question off the table.
//
// DEFECT FOUND HERE, FIXED IN THIS CHANGE (issue #770): Normal-mode decals used
// to write NOTHING, on EITHER backend. Decal_GBuffer_Normal.glsl declared its
// output at `layout(location = 0)` while the mode's draw map is {NONE, 1, NONE,
// NONE, NONE} — location 0 mapped to no attachment and location 1 was never
// written. The other three modes' locations and maps already agreed (the rule
// is "output location == G-Buffer RT index"), so the shader moved to
// `layout(location = 1)`. The Vulkan validation layer had said it in as many
// words while this tenant ran ("writes to [Output variable, Location 0,
// \"gNormalRoughAO\"] but there is no VkRenderingInfo::pColorAttachments[0] ...
// and this write is unused" — a WARNING, so it never tripped the zero-error
// gate), which was corroboration from outside the engine. The Normal block
// below now asserts the mode's real contract, like the other three.
//
// SECOND DEFECT FOUND HERE, FIXED IN THIS CHANGE (issue #853): this tenant
// could not see it, and that is the more general finding. FixtureDecalDispatch
// used to hand-write the decal's depth/blend/culling state and never call
// SetColorMask — so every channel assertion below was measuring the masks
// ExecuteOnGBuffer had installed, with nothing in between to disturb them.
// Production puts CommandDispatch::DrawDecal -> ApplyPODRenderState in between,
// and ApplyPODRenderState issues the GLOBAL SetColorMask, which is the indexed
// call for EVERY draw buffer on both backends — so on the real path every one
// of those masks was flattened before the draw and each mode wrote every
// channel of the attachments its draw map selected. The fixture now applies the
// production render state through the production function, which is what lets
// this tenant fail on that bug: the RMA arm's "RT0.rgb is masked out" and the
// Normal arm's "RT1.zw must survive" both go red without the fix.
//
// A per-draw contract verified through a dispatch function the production path
// does not use is verifying the setup, not the draw.
// =============================================================================
TEST_F(VulkanPassSuite, DecalGBufferModeMatrixMasksItsTargetRenderTargets)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    // The packets now carry a real PODRenderState index, so the render-state
    // table has to be up (that is the point — the production dispatch resolves
    // the index and applies it). Own the lifecycle only when nothing else does:
    // a renderer brought up by an earlier test in this process keeps the
    // manager alive process-wide, and shutting down what we do not own would
    // break every later test. Same rule as FrameDataBufferFixture.
    const bool ownsFrameData = !FrameDataBufferManager::IsInitialized();
    if (ownsFrameData)
        FrameDataBufferManager::Init();

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    // --- the four G-Buffer decal variants + the two forward ones ------------
    DecalDispatchScaffold scaffold;
    scaffold.AlbedoShader = Shader::Create("assets/shaders/Decal_GBuffer.glsl");
    scaffold.NormalShader = Shader::Create("assets/shaders/Decal_GBuffer_Normal.glsl");
    scaffold.RmaShader = Shader::Create("assets/shaders/Decal_GBuffer_RMA.glsl");
    scaffold.EmissiveShader = Shader::Create("assets/shaders/Decal_GBuffer_Emissive.glsl");
    ASSERT_TRUE(scaffold.AlbedoShader && scaffold.NormalShader && scaffold.RmaShader && scaffold.EmissiveShader);
    for (const auto& shader : { scaffold.AlbedoShader, scaffold.NormalShader, scaffold.RmaShader,
                                scaffold.EmissiveShader })
    {
        ASSERT_EQ(shader->GetCompilationStatus(), ShaderCompilationStatus::Ready)
            << "every decal G-Buffer variant must compile through shaderc (V1 pull branch)";
    }
    // The two forward-path variants ride the same V1 pull branch; their pass
    // shape (scene colour / WB-OIT) is the OIT machinery earlier tenants
    // already pin, so here they are compile-level.
    for (const char* forward : { "assets/shaders/Decal.glsl", "assets/shaders/Decal_OIT.glsl" })
    {
        auto shader = Shader::Create(forward);
        ASSERT_TRUE(shader);
        EXPECT_EQ(shader->GetCompilationStatus(), ShaderCompilationStatus::Ready)
            << forward << " must compile through shaderc (V1 pull branch)";
    }

    // --- scaffolding resources ----------------------------------------------
    ShaderBindingLayout::CameraUBO cameraData{};
    cameraData.ViewProjection = glm::mat4(1.0f);
    cameraData.View = glm::mat4(1.0f);
    cameraData.Projection = glm::mat4(1.0f);
    cameraData.PrevViewProjection = glm::mat4(1.0f);
    auto cameraUbo = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());

    scaffold.InstanceSSBO = StorageBuffer::Create(sizeof(InstanceData), ShaderBindingLayout::SSBO_INSTANCE_DATA);
    scaffold.DecalUbo = UniformBuffer::Create(ShaderBindingLayout::DecalUBO::GetSize(), ShaderBindingLayout::UBO_DECAL);
    scaffold.ProxyVao = MakeV1Quad(-1.0f, 1.0f, -1.0f, 1.0f, 0.5f);
    scaffold.ProxyIndexCount = 6;
    ASSERT_TRUE(scaffold.InstanceSSBO && scaffold.DecalUbo && scaffold.ProxyVao);
    g_DecalScaffold = &scaffold;

    // Decal source textures: white everywhere (the mode's channel routing, not
    // the texture content, is what is under test). RMA reads R=roughness,
    // G=metallic, B=AO; the normal map's (0.5, 0.5, 1) is the flat tangent
    // normal.
    auto whiteTexture = MakeSolidTexture(8, 255, 255, 255, 255);
    auto rmaTexture = MakeSolidTexture(8, 255, 255, 255, 255);
    auto normalTexture = MakeSolidTexture(8, 128, 128, 255, 255);
    ASSERT_TRUE(whiteTexture && rmaTexture && normalTexture);

    // --- the G-Buffer and its (separate) depth source -----------------------
    auto gbuffer = GBuffer::Create(kSize, kSize, 1);
    ASSERT_TRUE(gbuffer);
    Ref<Framebuffer> gbufferFB = gbuffer->GetSamplingFramebuffer();

    // The production per-sample call passes a DIFFERENT framebuffer for depth
    // sampling than for writing; this tenant uses that same two-argument form
    // deliberately. Sampling the write target's OWN depth while it is attached
    // is the documented mid-pass layout gap (a descriptor baked
    // SHADER_READ_ONLY against an image the scope holds in
    // DEPTH_STENCIL_ATTACHMENT_OPTIMAL) — out of scope here and not what the
    // attachment-map matrix is about.
    FramebufferSpecification depthSpec;
    depthSpec.Width = kSize;
    depthSpec.Height = kSize;
    depthSpec.Attachments = { FramebufferTextureFormat::Depth };
    Ref<Framebuffer> depthSourceFB = Framebuffer::Create(depthSpec);
    ASSERT_TRUE(depthSourceFB);

    auto decalPass = Ref<DecalRenderPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    decalPass->SetupFramebuffer(kSize, kSize);

    // Cleared G-Buffer state every chain starts from: a mid grey on the float
    // RTs (0.25 -> 64/255 on RT0) and entity id 7.
    constexpr f32 kClear = 0.25f;
    constexpr int kClearEntity = 7;
    // The world point the depth sample reconstructs: 0.749 * 2 - 1 = 0.498,
    // which sits in the middle of a box spanning z in [0, 1].
    constexpr f32 kSceneDepth = 191.0f / 255.0f;

    const auto makeCommand = [&](DrawDecalCommand::DecalMode mode)
    {
        DrawDecalCommand command{};
        command.header.type = CommandType::DrawDecal;
        command.vertexArrayID = scaffold.ProxyVao->GetRHIHandle();
        command.indexCount = scaffold.ProxyIndexCount;
        command.shaderRendererID = scaffold.ShaderFor(mode)->GetRHIHandle();
        command.decalTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.5f));
        command.inverseDecalTransform = glm::inverse(command.decalTransform);
        command.inverseViewProjection = glm::mat4(1.0f);
        command.decalColor = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
        // fadeDistance 0.001: the edge smoothstep saturates to 1 everywhere
        // except a sub-texel rim, so the footprint is a hard square.
        command.decalParams = glm::vec4(0.001f, 0.0f, 0.0f, 0.0f);
        command.albedoTextureID = whiteTexture->GetRHIHandle();
        command.normalTextureID = normalTexture->GetRHIHandle();
        command.rmaTextureID = rmaTexture->GetRHIHandle();
        command.mode = mode;
        command.transparent = 0;
        command.entityID = 42;
        // The same PODRenderState Renderer3D::DrawDecal builds for a deferred
        // decal of this mode — channel mask included. Shared builder, not a
        // copy: a tenant that hand-rolls this pins its own copy of the contract
        // (issue #853).
        command.renderStateIndex = FrameDataBufferManager::Get().AllocateRenderState(
            CreateDecalPODRenderState(mode, /*deferredPath=*/true));
        return command;
    };

    auto* vkGbuffer = static_cast<VulkanFramebuffer*>(gbufferFB.Raw());

    // Readback of one attachment, plus the two probe texels: (64, 64) is dead
    // centre of the decal footprint, (8, 8) is far outside it.
    struct AttachmentReadback
    {
        TArray64<u8> Bytes;
        u32 BytesPerPixel = 4;
    };
    const auto readAttachment = [&](u32 index, u32 bytesPerPixel)
    {
        AttachmentReadback out;
        out.BytesPerPixel = bytesPerPixel;
        EXPECT_TRUE(vkGbuffer->GetColorAttachmentImage(index)->GetData(out.Bytes, 0))
            << "G-Buffer RT" << index << " readback failed";
        return out;
    };
    const auto texel = [&](const AttachmentReadback& rb, u32 x, u32 y)
    {
        const sizet offset = (static_cast<sizet>(y) * kSize + x) * rb.BytesPerPixel;
        return TArray64<u8>(rb.Bytes.GetData() + offset, static_cast<i64>(rb.BytesPerPixel));
    };

    // Which attachments the mode's draw MAP puts in the rendering scope. Note
    // this is the map, NOT the shader's outputs: an attached-but-unwritten
    // attachment still takes a COLOR_ATTACHMENT_WRITE from the storeOp at
    // vkCmdEndRendering (which is exactly how its content survives), so its
    // readback barrier must name that as the source scope. Naming the transfer
    // clear instead is a WRITE_AFTER_WRITE the sync validation reports — RMA's
    // RT0, attached so its .a can be written while .rgb is masked off, is the
    // standing case that separates the two.
    const auto attachedBy = [](DrawDecalCommand::DecalMode mode)
    {
        switch (mode)
        {
            case DrawDecalCommand::DecalMode::Normal: // { NONE, 1, NONE, NONE, NONE }
                return std::array<bool, 5>{ false, true, false, false, false };
            case DrawDecalCommand::DecalMode::RMA: // { 0, 1, NONE, NONE, NONE }
                return std::array<bool, 5>{ true, true, false, false, false };
            case DrawDecalCommand::DecalMode::Emissive: // { NONE, NONE, 2, NONE, NONE }
                return std::array<bool, 5>{ false, false, true, false, false };
            case DrawDecalCommand::DecalMode::Albedo: // { 0, NONE, NONE, NONE, NONE }
            default:
                return std::array<bool, 5>{ true, false, false, false, false };
        }
    };

    const auto runMode = [&](DrawDecalCommand::DecalMode mode, const std::function<void(DrawDecalCommand&)>& adjust = {})
    {
        decalPass->ResetCommandBucket();
        DrawDecalCommand command = makeCommand(mode);
        if (adjust)
            adjust(command);
        SubmitDecalPacket(*decalPass, command);
        scaffold.Draws = 0;
        const auto attached = attachedBy(mode);

        SubmitFrame(
            [&]()
            {
                // Author the frame's starting state INSIDE the bracket: the
                // facade transfer clears are recorded commands.
                gbufferFB->ClearAllAttachments(glm::vec4(kClear), kClearEntity);
                RenderCommand::ClearFramebufferDepth(gbufferFB->GetRHIHandle(), 1.0f);
                RenderCommand::ClearFramebufferDepth(depthSourceFB->GetRHIHandle(), kSceneDepth);

                decalPass->ExecuteOnGBuffer(gbufferFB, depthSourceFB->GetDepthAttachmentHandle());

                // Every colour attachment plus the entity RT to the readback
                // layout, each naming its OWN last producer as the barrier's
                // source scope (the decal's attachment write where the mode's
                // map routed an output, the transfer clear everywhere else).
                for (u32 attachment = 0; attachment < 5u; ++attachment)
                {
                    RHI::Barrier toSampled{};
                    toSampled.Resource = gbufferFB->GetColorAttachmentHandle(attachment);
                    toSampled.Before = attached[attachment] ? RHI::Access::ColorAttachmentWrite
                                                            : RHI::Access::TransferWrite;
                    toSampled.After = RHI::Access::ShaderSampleRead;
                    api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
                }
            });

        EXPECT_EQ(scaffold.Draws, 1u) << "the mode's single decal packet must reach the dispatch";
        EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u) << "a decal draw dropped silently";
    };

    // --- Albedo: RT0.rgb only -----------------------------------------------
    {
        runMode(DrawDecalCommand::DecalMode::Albedo);
        const auto rt0 = readAttachment(0, 4);
        const auto inside = texel(rt0, 64, 64);
        const auto outside = texel(rt0, 8, 8);
        EXPECT_EQ(inside[0], 255) << "RT0.r takes the decal colour inside the projected box";
        EXPECT_EQ(inside[1], 0);
        EXPECT_EQ(inside[2], 0);
        EXPECT_EQ(inside[3], outside[3]) << "RT0.a (metallic) is masked out and must survive";
        EXPECT_EQ(outside[0], 64) << "outside the box the clear survives (0.25 -> 64)";

        for (const auto& [attachment, bytesPerPixel] :
             { std::pair<u32, u32>{ 1u, 8u }, { 2u, 8u }, { 3u, 4u }, { 4u, 4u } })
        {
            const auto rb = readAttachment(attachment, bytesPerPixel);
            EXPECT_EQ(texel(rb, 64, 64), texel(rb, 8, 8))
                << "Albedo mode must leave RT" << attachment << " byte-exact (NoAttachment hole)";
        }
    }

    // --- Emissive: RT2.rgb only, ADDITIVE, RT2.a preserved ------------------
    {
        runMode(DrawDecalCommand::DecalMode::Emissive);
        const auto rt2 = readAttachment(2, 8);
        const auto* halves = reinterpret_cast<const u16*>(rt2.Bytes.GetData());
        const auto emissiveAt = [&](u32 x, u32 y)
        {
            const sizet base = (static_cast<sizet>(y) * kSize + x) * 4;
            return std::array<f32, 4>{ HalfToFloat(halves[base]), HalfToFloat(halves[base + 1]),
                                       HalfToFloat(halves[base + 2]), HalfToFloat(halves[base + 3]) };
        };
        const auto inside = emissiveAt(64, 64);
        const auto outside = emissiveAt(8, 8);
        // The emissive decal is white * u_DecalColor (1,0,0) and RT2 blends
        // One/One over the 0.25 clear => 1.25 on red, clear elsewhere.
        EXPECT_NEAR(inside[0], kClear + 1.0f, 0.01f) << "RT2.r accumulates ADDITIVELY over the clear";
        EXPECT_NEAR(inside[1], kClear, 0.01f) << "the decal's green is 0 and the blend is additive";
        EXPECT_NEAR(inside[2], kClear, 0.01f);
        EXPECT_NEAR(inside[3], outside[3], 1e-4f) << "RT2.a (the unlit flag) is masked out";
        EXPECT_NEAR(outside[0], kClear, 0.01f);

        for (const auto& [attachment, bytesPerPixel] :
             { std::pair<u32, u32>{ 0u, 4u }, { 1u, 8u }, { 3u, 4u }, { 4u, 4u } })
        {
            const auto rb = readAttachment(attachment, bytesPerPixel);
            EXPECT_EQ(texel(rb, 64, 64), texel(rb, 8, 8))
                << "Emissive mode must leave RT" << attachment << " byte-exact";
        }
    }

    // --- RMA: RT0.a + RT1.zw, across TWO attachments ------------------------
    {
        runMode(DrawDecalCommand::DecalMode::RMA);
        const auto rt0 = readAttachment(0, 4);
        const auto inside0 = texel(rt0, 64, 64);
        const auto outside0 = texel(rt0, 8, 8);
        EXPECT_EQ(inside0[0], outside0[0]) << "RT0.rgb (albedo) is masked out under RMA";
        EXPECT_EQ(inside0[1], outside0[1]);
        EXPECT_EQ(inside0[2], outside0[2]);
        EXPECT_NE(inside0[3], outside0[3]) << "RT0.a (metallic) is the RMA mode's own channel";

        const auto rt1 = readAttachment(1, 8);
        const auto* halves = reinterpret_cast<const u16*>(rt1.Bytes.GetData());
        const auto normalAt = [&](u32 x, u32 y)
        {
            const sizet base = (static_cast<sizet>(y) * kSize + x) * 4;
            return std::array<f32, 4>{ HalfToFloat(halves[base]), HalfToFloat(halves[base + 1]),
                                       HalfToFloat(halves[base + 2]), HalfToFloat(halves[base + 3]) };
        };
        const auto inside1 = normalAt(64, 64);
        const auto outside1 = normalAt(8, 8);
        EXPECT_NEAR(inside1[0], outside1[0], 1e-4f) << "RT1.xy (the oct normal) is masked out under RMA";
        EXPECT_NEAR(inside1[1], outside1[1], 1e-4f);
        EXPECT_GT(std::abs(inside1[2] - outside1[2]) + std::abs(inside1[3] - outside1[3]), 0.01f)
            << "RT1.zw (roughness, AO) is the RMA mode's second channel pair";

        for (const auto& [attachment, bytesPerPixel] : { std::pair<u32, u32>{ 2u, 8u }, { 3u, 4u }, { 4u, 4u } })
        {
            const auto rb = readAttachment(attachment, bytesPerPixel);
            EXPECT_EQ(texel(rb, 64, 64), texel(rb, 8, 8))
                << "RMA mode must leave RT" << attachment << " byte-exact";
        }
    }

    // --- Normal: RT1.xy only, RT1.zw preserved (issue #770) -----------------
    {
        runMode(DrawDecalCommand::DecalMode::Normal);
        const auto rt1 = readAttachment(1, 8);
        const auto* halves = reinterpret_cast<const u16*>(rt1.Bytes.GetData());
        const auto normalAt = [&](u32 x, u32 y)
        {
            const sizet base = (static_cast<sizet>(y) * kSize + x) * 4;
            return std::array<f32, 4>{ HalfToFloat(halves[base]), HalfToFloat(halves[base + 1]),
                                       HalfToFloat(halves[base + 2]), HalfToFloat(halves[base + 3]) };
        };
        const auto inside = normalAt(64, 64);
        const auto outside = normalAt(8, 8);
        // The oct-encoded normal is asserted as "not the clear" rather than a
        // literal: it comes out of a screen-space derivative frame, so its exact
        // value depends on the reconstructed surface orientation. What the mode
        // owes is that RT1.xy MOVED inside the footprint — which is precisely
        // what a location-0 output could never do.
        EXPECT_GT(std::abs(inside[0] - outside[0]) + std::abs(inside[1] - outside[1]), 0.01f)
            << "RT1.xy (the oct normal) is the Normal mode's own channel pair — a decal that writes "
               "nothing here is issue #770 back (shader output location must equal the G-Buffer RT index)";
        EXPECT_NEAR(inside[2], outside[2], 1e-4f) << "RT1.z (roughness) is masked out and must survive";
        EXPECT_NEAR(inside[3], outside[3], 1e-4f) << "RT1.w (AO) is masked out and must survive";

        for (const auto& [attachment, bytesPerPixel] :
             { std::pair<u32, u32>{ 0u, 4u }, { 2u, 8u }, { 3u, 4u }, { 4u, 4u } })
        {
            const auto rb = readAttachment(attachment, bytesPerPixel);
            EXPECT_EQ(texel(rb, 64, 64), texel(rb, 8, 8))
                << "Normal mode must leave RT" << attachment << " byte-exact (NoAttachment hole)";
        }
    }

    // --- NormalAngleThreshold (#1754) ----------------------------------------
    // The receiver here is the plane the constant depth reconstructs, facing
    // +-Z. A decal projecting along its local Y (the default box) meets it
    // edge-on, so a threshold of 0.5 must leave it uncovered; the same decal
    // turned to project along Z covers it. Threshold 0 is the Albedo arm
    // above, which covers the same receiver with the same quad. Only the
    // projection turns: the proxy here is a screen quad placed by
    // decalTransform, which a 90 degree turn would make edge-on.
    {
        const auto albedoAt = [&](const glm::mat4& projection, f32 threshold)
        {
            runMode(DrawDecalCommand::DecalMode::Albedo, [&](DrawDecalCommand& command)
                    {
                        command.inverseDecalTransform = glm::inverse(projection);
                        command.decalParams.y = threshold; });
            const auto rt0 = readAttachment(0, 4);
            return texel(rt0, 64, 64)[0];
        };
        const glm::mat4 alongY = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.5f));
        const glm::mat4 alongZ = alongY * glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
        EXPECT_EQ(albedoAt(alongY, 0.5f), 64)
            << "a receiver edge-on to the projection axis is not covered at threshold 0.5 (the clear survives)";
        EXPECT_EQ(albedoAt(alongZ, 0.5f), 255) << "the same receiver facing the projection axis is covered";
    }

    // The entity RT is never in any decal draw map — decals must not stamp
    // their pickability over the underlying mesh.
    {
        const auto rt4 = readAttachment(4, 4);
        const auto* ids = reinterpret_cast<const i32*>(rt4.Bytes.GetData());
        EXPECT_EQ(ids[static_cast<sizet>(64) * kSize + 64], kClearEntity)
            << "RT4 (entity id) is outside every decal draw map";
    }

    g_DecalScaffold = nullptr;
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore)
        << "the attachment-map matrix must ride real implementations, not stubs";

    if (ownsFrameData)
        FrameDataBufferManager::Shutdown();
}

// =============================================================================
// DeferredOpaqueDecal (#691, second half): the graph node that
// owns the drain and the G-Buffer EXPORTS.
//
// The node declares writes on the blackboard's G-Buffer slots and drains the
// opaque decals into the G-Buffer. The slots are attachment VIEWS of the
// G-Buffer framebuffer, so that write is the export: downstream passes read
// the attachments themselves and nothing is copied (#1332). This tenant runs
// the UNMODIFIED node in the real graph and pins the EXPORT half: the views
// resolve to the G-Buffer's own attachments and the frame issues no copy.
//
// The DRAIN half is pinned by the ExecuteOnGBuffer tenant above and cannot be
// re-pinned here at ONE sample: in that configuration the node hands
// ExecuteOnGBuffer the same framebuffer for writing AND for depth sampling, so
// the decal fragment samples the very depth attachment the rendering scope
// holds — a descriptor baked SHADER_READ_ONLY against an image in
// DEPTH_STENCIL_ATTACHMENT_OPTIMAL. That is the already-documented mid-pass
// layout gap (its real fix is a read-only depth attachment layout the scope
// builder would have to choose from the depth-write state), not something to
// paper over with a tolerance: the sampled value is undefined, so the decal's
// footprint is not deterministic. The bucket is therefore left EMPTY here and
// the gap is reported.
//
// The multisample arm (GetSampleCount() > 1 + PerSampleLighting — which is
// also the configuration that would give the drain a separate depth
// framebuffer — needs multisample VulkanTexture2D attachments and
// GBuffer::Resolve, which this backend does not have yet. Reported, not
// worked around.
// =============================================================================
TEST_F(VulkanPassSuite, DeferredOpaqueDecalExportsTheGBufferThroughTheGraph)
{
    // The G-Buffer exports are attachment VIEWS of the G-Buffer framebuffer
    // (RenderPipeline::PopulateBlackboard), so the node's export is a declared
    // write on those views and nothing is copied: its consumers read the very
    // attachments its decals draw into. Before #1332 this tenant handed the
    // node two separate imported textures and pinned the copy into them, a
    // configuration the real pipeline never builds (the copy ledger shows the
    // node never copied a texel in a real frame). What stays pinned on Vulkan:
    // the node runs inside a graph frame without a dropped draw or a stub, its
    // views resolve to the G-Buffer's own attachments, and no copy is issued.
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    auto gbuffer = GBuffer::Create(kSize, kSize, 1);
    ASSERT_TRUE(gbuffer);
    Ref<Framebuffer> gbufferFB = gbuffer->GetSamplingFramebuffer();

    auto decalPass = Ref<DecalRenderPass>::Create();
    decalPass->SetupFramebuffer(kSize, kSize);

    auto opaqueDecalPass = Ref<DeferredOpaqueDecalPass>::Create();
    opaqueDecalPass->SetGBuffer(gbuffer);
    opaqueDecalPass->SetDecalPass(decalPass);
    opaqueDecalPass->SetPerSampleLighting(false);

    RenderGraph graph;
    graph.SetTransientMaterializationEnabled(true);
    auto& blackboard = graph.GetBlackboard();

    // GBuffer::AttachmentIndex order, as PopulateBlackboard declares it.
    RGResourceDesc gbufferDesc;
    gbufferDesc.Kind = RGResourceHandle::Kind::Framebuffer;
    gbufferDesc.Width = kSize;
    gbufferDesc.Height = kSize;
    gbufferDesc.Attachments = { RGResourceFormat::RGBA8UNorm, RGResourceFormat::RGBA16Float, RGResourceFormat::RGBA16Float,
                                RGResourceFormat::RGBA16Float, RGResourceFormat::R32Int, RGResourceFormat::RGBA16Float,
                                RGResourceFormat::Depth24Stencil8 };
    const auto resolved = graph.ImportFramebuffer(ResourceNames::GBufferResolved, gbufferFB, gbufferDesc);
    blackboard.GBuffer.GBufferAlbedo = graph.CreateFramebufferAttachmentView(ResourceNames::GBufferAlbedo, resolved, 0u);
    blackboard.Scene.SceneNormals = graph.CreateFramebufferAttachmentView(ResourceNames::SceneNormals, resolved, 1u);
    ASSERT_TRUE(blackboard.GBuffer.GBufferAlbedo.IsValid() && blackboard.Scene.SceneNormals.IsValid());

    graph.AddNode(opaqueDecalPass);
    graph.SetFinalPass("DeferredOpaqueDecalPass");
    graph.BuildFrameGraph();

    // The serial is process-wide: an earlier test's frame would satisfy "> 0".
    const u64 serialBefore = RenderTargetCopyLedger::GetLastFrame().Serial;
    const bool ledgerWas = Levers::RenderGraphCopyLedger();
    Levers::SetRenderGraphCopyLedger(true);
    SubmitFrame(
        [&]()
        {
            gbufferFB->ClearAllAttachments(glm::vec4(0.25f), 7);
            graph.Execute();
        });
    Levers::SetRenderGraphCopyLedger(ledgerWas);

    EXPECT_TRUE(opaqueDecalPass->GetTarget()) << "the node early-returned";
    for (const auto& failure : graph.GetResolveFailures())
    {
        ADD_FAILURE() << "DeferredOpaqueDecal resolve failure: pass='" << failure.PassName.ToView() << "' reason='"
                      << failure.Reason.ToView() << "' x" << failure.Count;
    }
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);

    EXPECT_EQ(graph.ResolveTextureHandle(blackboard.GBuffer.GBufferAlbedo), gbuffer->GetColorAttachmentHandle(GBuffer::Albedo))
        << "the albedo export must be the G-Buffer's own attachment";
    EXPECT_EQ(graph.ResolveTextureHandle(blackboard.Scene.SceneNormals), gbuffer->GetColorAttachmentHandle(GBuffer::Normal))
        << "the SceneNormals export must be the G-Buffer's own normal attachment";
    const RenderTargetCopyFrame copies = RenderTargetCopyLedger::GetLastFrame();
    EXPECT_GT(copies.Serial, serialBefore) << "the ledger saw no graph frame, so the zero below is vacuous";
    for (const auto& copy : copies.Copies)
    {
        ADD_FAILURE() << copy.Pass.ToStdString() << " copied " << copy.Source.ToStdString() << " into "
                      << copy.Destination.ToStdString() << ": a view export needs no copy";
    }

    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore);
}

// =============================================================================
// Occlusion queries (#691, second half — ADR item A6).
//
// The facade's query family is GL's: N independent query names, glBeginQuery /
// glEndQuery around the proxy draws, a host read next frame. Vulkan's is one
// VkQueryPool with N slots and three disciplines GL has no equivalent of — a
// per-slot vkCmdResetQueryPool before the write, a begin/end pair that may not
// straddle a render pass instance boundary, and a WAIT read that deadlocks on
// a slot no command buffer ever wrote. VulkanQueryRegistry + the scope-ending
// Begin/EndQuery are those three; this tenant is what proves them.
//
// Chain 1 (the counts): an occluder quad at z = 0.3 covering the LEFT half
// writes depth; two proxies at z = 0.6 are then drawn under Less with depth
// writes off, each inside its own query. The left proxy sits behind the
// occluder (zero samples pass); the right one is unoccluded (thousands do).
// The pair is what makes the assertion meaningful — "zero" alone is also what
// a query that never ran returns.
//
// Chain 2 (conditional rendering): BeginConditionalRender over the OCCLUDED
// query must skip the draws that follow, and over the VISIBLE one must not.
// The predicate is evaluated HOST-side here rather than through
// VK_EXT_conditional_rendering (see VulkanRendererAPI::BeginConditionalRender
// for why); the engine's only caller passes the previous frame's query, whose
// result is already resolved on the host, so the two are equivalent for it.
// Each framebuffer takes an UNCONDITIONAL baseline draw first: a pending clear
// with no draw behind it never materialises on Vulkan (the lazy scope folds it
// into a loadOp that never opens), so a skipped-only target has no defined
// content to assert against.
// =============================================================================
TEST_F(VulkanPassSuite, OcclusionQueriesCountSamplesAndGateConditionalRendering)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    auto depthOnlyShader = Shader::Create("assets/shaders/DepthPrepass.glsl");
    auto proxyShader = Shader::Create("assets/shaders/OcclusionProxy.glsl");
    ASSERT_TRUE(depthOnlyShader && proxyShader);
    ASSERT_EQ(depthOnlyShader->GetCompilationStatus(), ShaderCompilationStatus::Ready)
        << "DepthPrepass.glsl must compile through shaderc (V1 pull branch)";
    ASSERT_EQ(proxyShader->GetCompilationStatus(), ShaderCompilationStatus::Ready)
        << "OcclusionProxy.glsl must compile through shaderc (V1 pull branch)";
    // The masked prepass variant rides the same branch with SPARSE attribute
    // locations (0 and 2, no normal) — compile-pinned here.
    {
        auto maskShader = Shader::Create("assets/shaders/DepthPrepass_Mask.glsl");
        ASSERT_TRUE(maskShader);
        EXPECT_EQ(maskShader->GetCompilationStatus(), ShaderCompilationStatus::Ready)
            << "DepthPrepass_Mask.glsl must compile (sparse locations 0 and 2 over the same 8-float stride)";
    }

    ShaderBindingLayout::CameraUBO cameraData{};
    cameraData.ViewProjection = glm::mat4(1.0f);
    cameraData.View = glm::mat4(1.0f);
    cameraData.Projection = glm::mat4(1.0f);
    cameraData.PrevViewProjection = glm::mat4(1.0f);
    auto cameraUbo = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());

    const InstanceData identityInstance{};
    auto instanceSSBO = StorageBuffer::Create(sizeof(InstanceData), ShaderBindingLayout::SSBO_INSTANCE_DATA);
    instanceSSBO->SetData(&identityInstance, sizeof(identityInstance));
    instanceSSBO->Bind();

    auto occluder = MakeV1Quad(-1.0f, 0.0f, -1.0f, 1.0f, 0.3f);
    auto occludedProxy = MakeV1Quad(-0.8f, -0.2f, -0.5f, 0.5f, 0.6f);
    auto visibleProxy = MakeV1Quad(0.2f, 0.8f, -0.5f, 0.5f, 0.6f);
    ASSERT_TRUE(occluder && occludedProxy && visibleProxy);

    FramebufferSpecification sceneSpec;
    sceneSpec.Width = kSize;
    sceneSpec.Height = kSize;
    sceneSpec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::Depth };
    Ref<Framebuffer> sceneFramebuffer = Framebuffer::Create(sceneSpec);
    ASSERT_TRUE(sceneFramebuffer);

    std::array<RHI::ResourceHandle, 2> queries{ RHI::NullResource, RHI::NullResource };
    RenderCommand::CreateQueries(RHI::QueryType::OcclusionAnySamples, queries);
    ASSERT_TRUE(queries[0].IsValid()) << "CreateQueries must mint a real VkQueryPool-backed identity";
    ASSERT_TRUE(queries[1].IsValid());
    EXPECT_FALSE(RenderCommand::IsQueryResultAvailable(queries[0]))
        << "a query no command buffer has written must never report a result (the WAIT-deadlock guard)";

    // --- chain 1: the counts -------------------------------------------------
    SubmitFrame(
        [&]()
        {
            sceneFramebuffer->Bind();
            RenderCommand::SetViewport(0, 0, kSize, kSize);
            RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
            RenderCommand::Clear(); // colour + depth -> 1.0, folded into the first draw's loadOp
            RenderCommand::SetBlendState(false);
            RenderCommand::DisableCulling();

            // The occluder writes depth 0.3 over the left half.
            RenderCommand::SetDepthTest(true);
            RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
            RenderCommand::SetDepthMask(true);
            depthOnlyShader->Bind();
            occluder->Bind();
            RenderCommand::DrawIndexed(occluder, 6);

            // Proxies read depth, never write it (the production shape).
            RenderCommand::SetDepthMask(false);
            proxyShader->Bind();

            RenderCommand::BeginQuery(RHI::QueryType::OcclusionAnySamples, queries[0]);
            occludedProxy->Bind();
            RenderCommand::DrawIndexed(occludedProxy, 6);
            RenderCommand::EndQuery(RHI::QueryType::OcclusionAnySamples);

            RenderCommand::BeginQuery(RHI::QueryType::OcclusionAnySamples, queries[1]);
            visibleProxy->Bind();
            RenderCommand::DrawIndexed(visibleProxy, 6);
            RenderCommand::EndQuery(RHI::QueryType::OcclusionAnySamples);
        });

    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 3u) << "occluder + two proxies";
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);

    ASSERT_TRUE(RenderCommand::IsQueryResultAvailable(queries[0]))
        << "a submitted+fenced occlusion query must report available";
    ASSERT_TRUE(RenderCommand::IsQueryResultAvailable(queries[1]));
    EXPECT_EQ(RenderCommand::GetQueryResultU32(queries[0]), 0u)
        << "the proxy behind the occluder must pass ZERO samples";
    const u32 visibleSamples = RenderCommand::GetQueryResultU32(queries[1]);
    EXPECT_GT(visibleSamples, 0u) << "the unoccluded proxy must pass samples (a zero here would make the "
                                     "occluded assertion above vacuous)";
    EXPECT_EQ(RenderCommand::GetQueryResultU64(queries[1]), static_cast<u64>(visibleSamples))
        << "the 64-bit read must agree with the 32-bit one";

    // --- chain 2: the conditional-render gate --------------------------------
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));
    auto blackTexture = MakeSolidTexture(kSize, 0, 0, 0, 255);
    auto redTexture = MakeSolidTexture(kSize, 255, 0, 0, 255);
    ASSERT_TRUE(blackTexture && redTexture);

    FramebufferSpecification flatSpec;
    flatSpec.Width = kSize;
    flatSpec.Height = kSize;
    flatSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    Ref<Framebuffer> skippedTarget = Framebuffer::Create(flatSpec);
    Ref<Framebuffer> drawnTarget = Framebuffer::Create(flatSpec);
    ASSERT_TRUE(skippedTarget && drawnTarget);

    SubmitFrame(
        [&]()
        {
            const auto drawPattern = [&](const Ref<Texture2D>& pattern)
            {
                blitShader->Bind();
                RenderCommand::BindTexture(0, pattern->GetRHIHandle());
                const auto va = MeshPrimitives::GetFullscreenTriangle();
                va->Bind();
                RenderCommand::DrawIndexed(va);
            };

            RenderCommand::SetDepthTest(false);
            RenderCommand::SetDepthMask(false);
            RenderCommand::SetBlendState(false);
            RenderCommand::DisableCulling();

            // Plain array, not an initializer_list: its elements are const and
            // Ref<T> const-propagates, so Bind() would be unreachable.
            std::array<std::pair<Ref<Framebuffer>, RHI::ResourceHandle>, 2> chains{
                std::pair<Ref<Framebuffer>, RHI::ResourceHandle>{ skippedTarget, queries[0] },
                std::pair<Ref<Framebuffer>, RHI::ResourceHandle>{ drawnTarget, queries[1] }
            };
            for (auto& [target, query] : chains)
            {
                target->Bind();
                RenderCommand::SetViewport(0, 0, kSize, kSize);
                drawPattern(blackTexture); // unconditional baseline
                RenderCommand::BeginConditionalRender(query);
                drawPattern(redTexture);
                RenderCommand::EndConditionalRender();
                target->Unbind();
            }

            for (const auto& target : { skippedTarget, drawnTarget })
            {
                RHI::Barrier toSampled{};
                toSampled.Resource = target->GetColorAttachmentHandle(0);
                toSampled.Before = RHI::Access::ColorAttachmentWrite;
                toSampled.After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
            }
        });

    EXPECT_EQ(api.GetConditionallySkippedDrawsThisRecording(), 1u)
        << "exactly the draw predicated on the fully-occluded query";
    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 3u) << "two baselines + the one un-predicated draw";
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u) << "a conditional skip is not a drop";

    {
        TArray64<u8> skipped;
        TArray64<u8> drawn;
        auto* vkSkipped = static_cast<VulkanFramebuffer*>(skippedTarget.Raw());
        auto* vkDrawn = static_cast<VulkanFramebuffer*>(drawnTarget.Raw());
        ASSERT_TRUE(vkSkipped->GetColorAttachmentImage(0)->GetData(skipped, 0));
        ASSERT_TRUE(vkDrawn->GetColorAttachmentImage(0)->GetData(drawn, 0));
        const sizet centre = ((static_cast<sizet>(64) * kSize) + 64) * 4;
        EXPECT_EQ(skipped[centre + 0], 0) << "the occluded predicate must have skipped the red draw";
        EXPECT_EQ(drawn[centre + 0], 255) << "the visible predicate must have let the red draw through";
        EXPECT_EQ(drawn[centre + 1], 0);
    }

    // Query pools are device objects: retire them before the fixture's device
    // teardown or the object tracker reports the leak as a validation error.
    vkDeviceWaitIdle(m_Device->GetDevice());
    RenderCommand::DeleteQueries(queries);
    EXPECT_FALSE(RenderCommand::IsQueryResultAvailable(queries[0]))
        << "a deleted query's handle must be stale, never a silent zero";

    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore)
        << "the query family must ride real VkQueryPool implementations, not stubs";
}

// =============================================================================
// SceneRenderPass (#691, first half): the Deferred FLOOR.
//
// The full opaque bucket is DISPROPORTIONATE here and this is exactly what it
// would take: CommandDispatch::DrawMesh reads Renderer3D's own per-frame
// objects (s_Data.CameraUBO / MaterialUBO / BoneMatricesUBO, the SSBO-15
// InstanceBuffer) through CommandDispatch::SetUBOReferences, and mid-suite
// those are live GL-currency objects with no setter to re-home them onto this
// device — so a packet-path bucket would bind foreign handles over the
// fixture's Vulkan ones. Seeding it needs either a Renderer3D re-home on
// Vulkan (the ParticleBatchRenderer discipline, but for the whole renderer) or
// a fixture dispatch like the decal tenant's; the material half additionally
// wants CommandDispatch::UploadMaterialForDirectDraw. Documented, not faked.
//
// What this tenant DOES run is the rest of SceneRenderPass::Execute, unmodified
// and in the real graph, on the Deferred path with DebugChannel 3:
//   * the deferred resource preparation — a real 6-attachment GBuffer created
//     by the pass itself at the Init spec's size;
//   * BOTH clears the pass owes (the scene FB's, which exists so a Forward ->
//     Deferred switch cannot leave stale entity-ID / normal attachments, and
//     the G-Buffer's);
//   * BlitGBufferDebug(3) — the RMA channel, which is a REAL fullscreen draw
//     (DebugGBuffer_RMA.glsl, whose V3 pull branch is this batch's sibling
//     change) narrowed onto attachment 0 by SetFramebufferDrawAttachments,
//     followed by RestoreAllFramebufferDrawAttachments and a depth
//     BlitFramebuffer from the G-Buffer;
//   * the pass's shader/VAO unbind hygiene (BindShaderProgram(NullResource)).
//
// The contract is arithmetic, not "it drew something": the RMA shader gathers
// (RT1.z, RT0.a, RT1.w) = (roughness, metallic, ao), and the G-Buffer clear the
// pass itself performs is (0.1, 0.1, 0.1, 1.0) — so attachment 0 must come out
// (0.1, 1.0, 1.0) exactly. A narrowing that failed to restore, a blit that hit
// the wrong attachment, or a G-Buffer that was never cleared all move it.
// =============================================================================
TEST_F(VulkanPassSuite, DeferredDebugDisplaysAlbedoAndRmaAfterTheSceneClear)
{
    for (const u32 channel : { 1u, 3u })
    {
        SCOPED_TRACE(channel);
        constexpr u32 kSize = 128;
        VulkanFrameArena::Get().BeginFrame(0);

        auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());

        // The pass branches on process-global renderer settings; force the
        // Deferred + RMA-debug configuration and restore on exit.
        auto& settings = Renderer3D::GetRendererSettings();
        struct ScopedRendererSettings
        {
            RendererSettings& m_Settings;
            const RenderingPath m_Path = m_Settings.Path;
            const u32 m_DebugChannel = m_Settings.Deferred.DebugChannel;
            const u32 m_Samples = m_Settings.Deferred.MSAASampleCount;
            const bool m_PerSample = m_Settings.Deferred.PerSampleLighting;
            ~ScopedRendererSettings()
            {
                m_Settings.Path = m_Path;
                m_Settings.Deferred.DebugChannel = m_DebugChannel;
                m_Settings.Deferred.MSAASampleCount = m_Samples;
                m_Settings.Deferred.PerSampleLighting = m_PerSample;
            }
        } scopedSettings{ settings };
        settings.Path = RenderingPath::Deferred;
        settings.Deferred.DebugChannel = 3; // the RMA gather — the one channel that is a DRAW
        settings.Deferred.MSAASampleCount = 1;
        settings.Deferred.PerSampleLighting = false;

        // The scene FB the graph hands the pass: colour + an entity-ID attachment
        // (so the "clear the scene FB even in Deferred" half has something to
        // prove) + depth for the debug blit's destination.
        FramebufferSpecification sceneSpec;
        sceneSpec.Width = kSize;
        sceneSpec.Height = kSize;
        sceneSpec.Attachments = { FramebufferTextureFormat::RGBA16F, FramebufferTextureFormat::RED_INTEGER,
                                  FramebufferTextureFormat::Depth };
        Ref<Framebuffer> sceneFramebuffer = Framebuffer::Create(sceneSpec);
        ASSERT_TRUE(sceneFramebuffer);

        auto scenePass = Ref<SceneRenderPass>::Create();
        FramebufferSpecification initSpec;
        initSpec.Width = kSize;
        initSpec.Height = kSize;
        initSpec.Attachments = { FramebufferTextureFormat::RGBA16F, FramebufferTextureFormat::RED_INTEGER,
                                 FramebufferTextureFormat::Depth };
        scenePass->Init(initSpec);

        RenderGraph graph;
        graph.SetTransientMaterializationEnabled(true);
        auto& blackboard = graph.GetBlackboard();
        // Setup() reads the path from the configuration the blackboard was
        // populated from (issue #1333), not from the global settings; this graph
        // is populated by hand, so the path is set here as well.
        blackboard.Config.Path = RenderingPath::Deferred;

        RGResourceDesc sceneDesc;
        sceneDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        sceneDesc.Format = RGResourceFormat::RGBA16Float;
        sceneDesc.Width = kSize;
        sceneDesc.Height = kSize;
        blackboard.Scene.SceneColor =
            graph.DeclareTransientFramebuffer(ResourceNames::SceneColor, sceneDesc, sceneFramebuffer);
        // Scene.SceneDepth / GBuffer.Velocity are deliberately left unset: those
        // export slots lower to CopyImageSubData, and a D24S8 -> RGBA8 copy is a
        // format-incompatible transfer (a depth/stencil source demands an exactly
        // matching destination). Exporting into real depth-format transients is
        // the graph's production shape and a separate concern from this floor.

        graph.AddNode(scenePass);
        auto debugPass = Ref<DeferredLightingPass>::Create();
        debugPass->SetScenePass(scenePass.Raw());
        debugPass->SetDebugChannel(channel);
        graph.AddNode(debugPass);
        graph.AddExecutionDependency("SceneRenderPass", "DeferredLightingPass");
        graph.SetFinalPass("DeferredLightingPass");
        graph.BuildFrameGraph();

        SubmitFrame(
            [&]()
            {
                graph.Execute();

                RHI::Barrier colorToSampled{};
                colorToSampled.Resource = sceneFramebuffer->GetColorAttachmentHandle(0);
                colorToSampled.Before = RHI::Access::ColorAttachmentWrite;
                colorToSampled.After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &colorToSampled, 1 });

                RHI::Barrier entityToSampled{};
                entityToSampled.Resource = sceneFramebuffer->GetColorAttachmentHandle(1);
                entityToSampled.Before = RHI::Access::TransferWrite; // its last write is the pass's clear
                entityToSampled.After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &entityToSampled, 1 });
            });

        EXPECT_TRUE(scenePass->GetTarget()) << "the pass early-returned before resolving its target";
        ASSERT_TRUE(scenePass->GetGBuffer()) << "the Deferred path must have created a G-Buffer";
        EXPECT_EQ(scenePass->GetGBuffer()->GetWidth(), kSize);
        for (const auto& failure : graph.GetResolveFailures())
        {
            ADD_FAILURE() << "ScenePass resolve failure: pass='" << failure.PassName.ToView() << "' reason='" << failure.Reason.ToView()
                          << "' x" << failure.Count;
        }
        EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 1u) << "exactly the RMA debug gather";
        EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);

        TArray64<u8> rendered;
        auto* vkScene = static_cast<VulkanFramebuffer*>(sceneFramebuffer.Raw());
        ASSERT_TRUE(vkScene->GetColorAttachmentImage(0)->GetData(rendered, 0));
        ASSERT_EQ(rendered.Num(), static_cast<sizet>(kSize) * kSize * 8);
        const auto* halves = reinterpret_cast<const u16*>(rendered.GetData());
        Ref<Framebuffer> sourceFramebuffer = scenePass->GetGBuffer()->GetSamplingFramebuffer();
        TArray64<u8> albedo;
        ASSERT_TRUE(static_cast<VulkanFramebuffer*>(sourceFramebuffer.Raw())->GetColorAttachmentImage(0)->GetData(albedo, 0));
        ASSERT_EQ(albedo.Num(), static_cast<sizet>(kSize) * kSize * 4);
        for (const auto& [x, y] : { std::pair<u32, u32>{ 8, 8 }, { 64, 64 }, { 120, 120 } })
        {
            const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
            // Pin conversion against the actual UNORM texels, rather than
            // assuming which way the clear quantizes 0.1 * 255 = 25.5.
            for (sizet component = 0; component < 3u; ++component)
                EXPECT_NEAR(static_cast<f32>(albedo[i + component]), 25.5f, 0.5f);
            EXPECT_NEAR(HalfToFloat(halves[i]), channel == 1u ? static_cast<f32>(albedo[i]) / 255.0f : 0.1f, 0.0001f);
            EXPECT_NEAR(HalfToFloat(halves[i + 1]), channel == 1u ? static_cast<f32>(albedo[i + 1]) / 255.0f : 1.0f, 0.0001f);
            EXPECT_NEAR(HalfToFloat(halves[i + 2]), channel == 1u ? static_cast<f32>(albedo[i + 2]) / 255.0f : 1.0f, 0.0001f);
        }

        TArray64<u8> entityBytes;
        ASSERT_TRUE(vkScene->GetColorAttachmentImage(1)->GetData(entityBytes, 0));
        const auto* entityIds = reinterpret_cast<const i32*>(entityBytes.GetData());
        EXPECT_EQ(entityIds[static_cast<sizet>(64) * kSize + 64], -1)
            << "the Deferred path still clears the SCENE framebuffer's non-colour attachments";
    }
}

// =============================================================================
// SHADOW: the layered depth path + the skinned two-stream pull
// =============================================================================
namespace
{
    // The V2 bone stream (32 B: uvec4 BoneIDs @0, vec4 Weights @16) as a
    // SECOND vertex buffer on the same VAO — exactly what
    // MeshSource::BuildBoneInfluenceBuffer builds, so it lands on VAO stream 1
    // and AssembleAndPushRootData resolves it for pull binding 63.
    // Ref<T> const-propagates, so a const& would make AddVertexBuffer unreachable.
    void AddBoneStream(Ref<VertexArray>& vao, u32 vertexCount, u32 boneIndex)
    {
        struct BoneVertex
        {
            u32 BoneIDs[4];
            f32 Weights[4];
        };
        static_assert(sizeof(BoneVertex) == 32, "V2 stride is 32 bytes / 8 floats");
        std::vector<BoneVertex> influences(vertexCount);
        for (auto& influence : influences)
        {
            influence.BoneIDs[0] = boneIndex;
            influence.BoneIDs[1] = 0u;
            influence.BoneIDs[2] = 0u;
            influence.BoneIDs[3] = 0u;
            influence.Weights[0] = 1.0f;
            influence.Weights[1] = 0.0f;
            influence.Weights[2] = 0.0f;
            influence.Weights[3] = 0.0f;
        }
        auto boneVB = VertexBuffer::Create(reinterpret_cast<f32*>(influences.data()),
                                           static_cast<u32>(influences.size() * sizeof(BoneVertex)));
        boneVB->SetLayout({ { ShaderDataType::Int4, "a_BoneIDs" }, { ShaderDataType::Float4, "a_BoneWeights" } });
        vao->AddVertexBuffer(boneVB);
    }

    // Read ONE layer of a depth texture array back to the host. No engine
    // readback exists for a Texture2DArray and none is added for a test: this
    // is VulkanTexture2D::GetData's body with the layer in the copy's
    // subresource, and it assumes the caller left the array in
    // SHADER_READ_ONLY (the tenant issues that barrier inside its frame, so
    // the engine's layout tracker agrees).
    bool ReadDepthArrayLayer(const Ref<Texture2DArray>& array, u32 layer, std::vector<f32>& outDepth)
    {
        outDepth.clear();
        auto* device = VulkanDevice::Get();
        if (device == nullptr || !array)
            return false;
        const u64 native = RHI::ResourceRegistry::Get().ResolveNativeForBackend(array->GetRHIHandle());
        if (native == 0u)
            return false;
        const auto image = reinterpret_cast<VkImage>(native);
        const u32 width = array->GetWidth();
        const u32 height = array->GetHeight();
        const u64 sizeBytes = static_cast<u64>(width) * height * sizeof(f32);

        VkBufferCreateInfo readbackInfo{};
        readbackInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        readbackInfo.size = sizeBytes;
        readbackInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VmaAllocationCreateInfo readbackAlloc{};
        readbackAlloc.usage = VMA_MEMORY_USAGE_AUTO;
        readbackAlloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VkBuffer readback = VK_NULL_HANDLE;
        VmaAllocation readbackAllocation = VK_NULL_HANDLE;
        VmaAllocationInfo readbackOut{};
        if (vmaCreateBuffer(device->GetAllocator(), &readbackInfo, &readbackAlloc, &readback, &readbackAllocation,
                            &readbackOut) != VK_SUCCESS)
        {
            return false;
        }

        const auto recordBarrier = [&](VkCommandBuffer cmd, VkImageLayout oldLayout, VkImageLayout newLayout)
        {
            VkImageMemoryBarrier2 barrier{};
            barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
            barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT;
            barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
            barrier.oldLayout = oldLayout;
            barrier.newLayout = newLayout;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = image;
            barrier.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0u, 1u, layer, 1u };
            VkDependencyInfo dependency{};
            dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
            dependency.imageMemoryBarrierCount = 1;
            dependency.pImageMemoryBarriers = &barrier;
            vkCmdPipelineBarrier2(cmd, &dependency);
        };

        const bool ok = VulkanOneShot::Submit(
            "VulkanPassSuite::ReadDepthArrayLayer",
            [&](VkCommandBuffer cmd)
            {
                recordBarrier(cmd, device->GetSampledImageLayout(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
                VkBufferImageCopy region{};
                region.imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0u, layer, 1u };
                region.imageExtent = { width, height, 1u };
                vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1u, &region);
                recordBarrier(cmd, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, device->GetSampledImageLayout());
                // The fence wait alone does not make the copy's writes visible to
                // the host: a transfer-write -> host-read dependency does.
                VkMemoryBarrier2 toHost{};
                toHost.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
                toHost.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
                toHost.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
                toHost.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
                toHost.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
                VkDependencyInfo hostDependency{};
                hostDependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
                hostDependency.memoryBarrierCount = 1;
                hostDependency.pMemoryBarriers = &toHost;
                vkCmdPipelineBarrier2(cmd, &hostDependency);
            });

        if (ok)
        {
            vmaInvalidateAllocation(device->GetAllocator(), readbackAllocation, 0, sizeBytes);
            outDepth.resize(static_cast<sizet>(width) * height);
            std::memcpy(outDepth.data(), readbackOut.pMappedData, sizeBytes);
        }
        vmaDestroyBuffer(device->GetAllocator(), readback, readbackAllocation);
        return ok;
    }
} // namespace

// The §4 layered-depth contract, and the A3 two-stream skinned pull that rides
// with it. ONE depth-only framebuffer walks TWO layers of a 2-layer depth array
// exactly as ShadowRenderPass walks its cascades: AttachDepthTextureArrayLayer,
// ClearDepthOnly, draw. Cascade 0 draws through ShadowDepth.glsl (V1 pull only);
// cascade 1 through ShadowDepthSkinned.glsl, whose vertices are skinned by BONE
// 1 — a pure +1.0 x translation. Both cascades author the SAME quad on the LEFT
// half, so:
//   * a stubbed AttachDepthTextureArrayLayer leaves both layers at the clear
//     value (nothing renders into the array at all),
//   * a scope that survives the layer change paints cascade 1 into cascade 0,
//   * an unfed bone stream (binding 63 -> zero address) reads bone id 0, the
//     IDENTITY palette entry, and leaves cascade 1's quad on the LEFT.
// The assertions therefore read both halves of both layers.
TEST_F(VulkanPassSuite, ShadowCascadesRenderIntoTheirOwnDepthArrayLayers)
{
    constexpr u32 kSize = 64;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    auto shadowShader = Shader::Create("assets/shaders/ShadowDepth.glsl");
    auto skinnedShader = Shader::Create("assets/shaders/ShadowDepthSkinned.glsl");
    ASSERT_TRUE(shadowShader && skinnedShader);
    ASSERT_EQ(shadowShader->GetCompilationStatus(), ShaderCompilationStatus::Ready)
        << "ShadowDepth.glsl must compile through shaderc (V1 pull branch)";
    ASSERT_EQ(skinnedShader->GetCompilationStatus(), ShaderCompilationStatus::Ready)
        << "ShadowDepthSkinned.glsl must compile through shaderc (V1 + V2 two-stream pull)";
    // The other four skinned shaders ride the identical branch — compile-pinned
    // here so a broken bone-stream declaration cannot reach a live scene
    // unnoticed (they need G-buffer/forward targets a shadow tenant has not).
    for (const char* path : { "assets/shaders/PBR_MultiLight_Skinned.glsl",
                              "assets/shaders/PBR_GBuffer_Skinned.glsl",
                              "assets/shaders/DepthPrepass_Skinned.glsl",
                              "assets/shaders/DepthPrepass_MaskSkinned.glsl" })
    {
        auto skinned = Shader::Create(path);
        ASSERT_TRUE(skinned) << path;
        EXPECT_EQ(skinned->GetCompilationStatus(), ShaderCompilationStatus::Ready)
            << path << " must compile through shaderc (V1 @57 + V2 @63)";
    }

    // --- every binding the two shaders declare -------------------------------
    ShaderBindingLayout::CameraUBO cameraData{};
    cameraData.ViewProjection = glm::mat4(1.0f);
    cameraData.View = glm::mat4(1.0f);
    cameraData.Projection = glm::mat4(1.0f);
    cameraData.PrevViewProjection = glm::mat4(1.0f);
    auto cameraUbo = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());

    const InstanceData identityInstance{};
    auto instanceSSBO = StorageBuffer::Create(sizeof(InstanceData), ShaderBindingLayout::SSBO_INSTANCE_DATA);
    instanceSSBO->SetData(&identityInstance, sizeof(identityInstance));
    instanceSSBO->Bind();

    // AnimationMatrices (binding 4): 100 mat4. Entry 0 is the IDENTITY (the
    // value a zero-address bone pull would select), entry 1 translates +1.0 in
    // x — one full NDC half — so a correctly pulled bone id lands the quad on
    // the RIGHT and a dropped one leaves it on the LEFT.
    std::vector<glm::mat4> bonePalette(100, glm::mat4(1.0f));
    bonePalette[1] = glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 0.0f, 0.0f));
    auto boneUbo = UniformBuffer::Create(static_cast<u32>(bonePalette.size() * sizeof(glm::mat4)),
                                         ShaderBindingLayout::UBO_ANIMATION);
    boneUbo->SetData(bonePalette.data(), static_cast<u32>(bonePalette.size() * sizeof(glm::mat4)));

    // Both cascades author the same LEFT-half quad; the skinned one is moved
    // right by bone 1. Different depths so a layer that received the wrong
    // cascade is visible in the value as well as the position.
    constexpr f32 kStaticDepth = 0.25f;
    constexpr f32 kSkinnedDepth = 0.75f;
    auto staticQuad = MakeV1Quad(-1.0f, 0.0f, -1.0f, 1.0f, kStaticDepth);
    auto skinnedQuad = MakeV1Quad(-1.0f, 0.0f, -1.0f, 1.0f, kSkinnedDepth);
    ASSERT_TRUE(staticQuad && skinnedQuad);
    AddBoneStream(skinnedQuad, 4u, 1u);

    // The layered depth array + the depth-only framebuffer that walks it —
    // ShadowRenderPass::Init's shape verbatim (ShadowDepth attachment, the
    // internal depth texture the per-layer attach replaces).
    Texture2DArraySpecification arraySpec;
    arraySpec.Width = kSize;
    arraySpec.Height = kSize;
    arraySpec.Layers = 2;
    arraySpec.Format = Texture2DArrayFormat::DEPTH_COMPONENT32F;
    arraySpec.DepthComparisonMode = true;
    auto cascades = Texture2DArray::Create(arraySpec);
    ASSERT_TRUE(cascades);
    ASSERT_EQ(cascades->GetLayers(), 2u);

    FramebufferSpecification shadowSpec;
    shadowSpec.Width = kSize;
    shadowSpec.Height = kSize;
    shadowSpec.Attachments = { FramebufferTextureFormat::ShadowDepth };
    Ref<Framebuffer> shadowFramebuffer = Framebuffer::Create(shadowSpec);
    ASSERT_TRUE(shadowFramebuffer);

    SubmitFrame(
        [&]()
        {
            shadowFramebuffer->Bind();
            RenderCommand::SetViewport(0, 0, kSize, kSize);
            RenderCommand::SetBlendState(false);
            // The production pass front-face-culls; the tenant's quads are
            // authored in raw clip space with no projection seam applied, so
            // culling is off (the seam's global winding flip would otherwise
            // decide the result rather than the layer selection).
            RenderCommand::DisableCulling();
            RenderCommand::SetDepthTest(true);
            RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
            RenderCommand::SetDepthMask(true);

            // --- cascade 0: static caster ------------------------------------
            shadowFramebuffer->AttachDepthTextureArrayLayer(cascades->GetRHIHandle(), 0u);
            RenderCommand::ClearDepthOnly();
            shadowShader->Bind();
            staticQuad->Bind();
            RenderCommand::DrawIndexed(staticQuad, 6);

            // --- cascade 1: skinned caster -----------------------------------
            shadowFramebuffer->AttachDepthTextureArrayLayer(cascades->GetRHIHandle(), 1u);
            RenderCommand::ClearDepthOnly();
            skinnedShader->Bind();
            skinnedQuad->Bind();
            RenderCommand::DrawIndexed(skinnedQuad, 6);

            // Hand both layers to the readback in the layout its one-shot
            // assumes, through the engine's own barrier path so the layout
            // tracker stays true.
            std::array<RHI::Barrier, 2> toSampled{};
            for (u32 layer = 0; layer < 2u; ++layer)
            {
                toSampled[layer].Resource = cascades->GetRHIHandle();
                toSampled[layer].Range.BaseMip = 0u;
                toSampled[layer].Range.MipCount = 1u;
                toSampled[layer].Range.BaseLayer = layer;
                toSampled[layer].Range.LayerCount = 1u;
                toSampled[layer].Before = RHI::Access::DepthStencilAttachmentWrite;
                toSampled[layer].After = RHI::Access::ShaderSampleRead;
            }
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span<const RHI::Barrier>{ toSampled });
        });

    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 2u) << "one draw per cascade";
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u) << "a cascade draw dropped silently";
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore)
        << "AttachDepthTextureArrayLayer must no longer be an unimplemented stub";

    std::vector<f32> cascade0;
    std::vector<f32> cascade1;
    ASSERT_TRUE(ReadDepthArrayLayer(cascades, 0u, cascade0)) << "layer 0 readback failed";
    ASSERT_TRUE(ReadDepthArrayLayer(cascades, 1u, cascade1)) << "layer 1 readback failed";
    ASSERT_EQ(cascade0.size(), static_cast<sizet>(kSize) * kSize);
    ASSERT_EQ(cascade1.size(), static_cast<sizet>(kSize) * kSize);

    const auto sample = [&](const std::vector<f32>& layer, u32 x, u32 y)
    { return layer[static_cast<sizet>(y) * kSize + x]; };
    constexpr u32 kLeftX = kSize / 4; // inside the authored quad
    constexpr u32 kRightX = 3 * kSize / 4;
    constexpr u32 kRow = kSize / 2;

    // Layer 0 carries ONLY the static cascade: near on the left, cleared right.
    EXPECT_NEAR(sample(cascade0, kLeftX, kRow), kStaticDepth, 1e-4f)
        << "cascade 0's left half must carry the static caster's depth";
    EXPECT_NEAR(sample(cascade0, kRightX, kRow), 1.0f, 1e-4f)
        << "cascade 0's right half must stay at the ClearDepthOnly value — a cascade-1 draw that leaked "
           "into layer 0 (a scope surviving the layer change) lands exactly here";

    // Layer 1 carries ONLY the skinned cascade, translated to the RIGHT half by
    // bone 1. Its left half must be clear: that is the assertion the two-stream
    // pull actually earns — a zero-address bone buffer selects bone 0
    // (identity) and would leave the quad on the left instead.
    EXPECT_NEAR(sample(cascade1, kRightX, kRow), kSkinnedDepth, 1e-4f)
        << "cascade 1's right half must carry the SKINNED caster — bone 1's +1.0 x translation, i.e. the "
           "V2 bone stream really arrived on pull binding 63";
    EXPECT_NEAR(sample(cascade1, kLeftX, kRow), 1.0f, 1e-4f)
        << "cascade 1's left half must be clear — a dropped bone stream reads bone id 0 (identity) and "
           "would leave the quad here";
}

// THE GROOM SPLIT OF A CASCADE (#1533), the sequence ShadowRenderPass records
// when a groom casts: the layer's opaque casters, a copy of the layer into the
// opaque cascades, then the grooms on top of the SAME layer, UNCLEARED. A
// strand samples the copy at itself so the body shadows it and its own fur
// does not; every other receiver samples the full layer. Three things must
// hold on Vulkan, and each failure lands somewhere the samples below read:
//
//   * the copy must take the DEPTH aspect of the right LAYER (layer 1 here,
//     so a copy that ignores the z offset reads layer 0's clear);
//   * the copy must land BEFORE the second half -- a copy recorded after it,
//     or one that reads the image mid-scope, carries the "fur" into the copy;
//   * the second half must LOAD the layer, not clear it: the opaque quad has
//     to survive in the full map where the fur quad does not cover it.
TEST_F(VulkanPassSuite, AGroomSplitCascadeCopiesItsOpaqueHalfAndLoadsItUnderTheGrooms)
{
    constexpr u32 kSize = 64;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    auto shadowShader = Shader::Create("assets/shaders/ShadowDepth.glsl");
    ASSERT_TRUE(shadowShader);
    ASSERT_EQ(shadowShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    ShaderBindingLayout::CameraUBO cameraData{};
    cameraData.ViewProjection = glm::mat4(1.0f);
    cameraData.View = glm::mat4(1.0f);
    cameraData.Projection = glm::mat4(1.0f);
    cameraData.PrevViewProjection = glm::mat4(1.0f);
    auto cameraUbo = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());
    const InstanceData identityInstance{};
    auto instanceSSBO = StorageBuffer::Create(sizeof(InstanceData), ShaderBindingLayout::SSBO_INSTANCE_DATA);
    instanceSSBO->SetData(&identityInstance, sizeof(identityInstance));
    instanceSSBO->Bind();

    // The OPAQUE caster covers the left half at 0.5; the "fur" covers the
    // middle half, NEARER, at 0.25 -- over part of the opaque quad and part of
    // the cleared right half.
    constexpr f32 kOpaqueDepth = 0.5f;
    constexpr f32 kFurDepth = 0.25f;
    auto opaqueQuad = MakeV1Quad(-1.0f, 0.0f, -1.0f, 1.0f, kOpaqueDepth);
    auto furQuad = MakeV1Quad(-0.5f, 0.5f, -1.0f, 1.0f, kFurDepth);
    ASSERT_TRUE(opaqueQuad && furQuad);

    Texture2DArraySpecification arraySpec;
    arraySpec.Width = kSize;
    arraySpec.Height = kSize;
    arraySpec.Layers = 2;
    arraySpec.Format = Texture2DArrayFormat::DEPTH_COMPONENT32F;
    arraySpec.DepthComparisonMode = true;
    auto cascades = Texture2DArray::Create(arraySpec);
    auto opaqueCopy = Texture2DArray::Create(arraySpec);
    ASSERT_TRUE(cascades && opaqueCopy);

    FramebufferSpecification shadowSpec;
    shadowSpec.Width = kSize;
    shadowSpec.Height = kSize;
    shadowSpec.Attachments = { FramebufferTextureFormat::ShadowDepth };
    Ref<Framebuffer> shadowFramebuffer = Framebuffer::Create(shadowSpec);
    ASSERT_TRUE(shadowFramebuffer);

    constexpr u32 kLayer = 1u;
    SubmitFrame(
        [&]()
        {
            shadowFramebuffer->Bind();
            RenderCommand::SetViewport(0, 0, kSize, kSize);
            RenderCommand::SetBlendState(false);
            RenderCommand::DisableCulling();
            RenderCommand::SetDepthTest(true);
            RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
            RenderCommand::SetDepthMask(true);
            shadowShader->Bind();

            // The opaque half.
            shadowFramebuffer->AttachDepthTextureArrayLayer(cascades->GetRHIHandle(), kLayer);
            RenderCommand::ClearDepthOnly();
            opaqueQuad->Bind();
            RenderCommand::DrawIndexed(opaqueQuad, 6);

            // The copy, between the halves -- a RECT, as the pass copies only
            // the receivers' texels: offset on both axes so a backend that
            // dropped the offsets would leave the sampled row uninitialised.
            RenderCommand::CopyImageSubDataRegion(cascades->GetRHIHandle(), RendererAPI::TextureTargetType::Texture2DArray,
                                                  0, 4, 16, static_cast<i32>(kLayer), opaqueCopy->GetRHIHandle(),
                                                  RendererAPI::TextureTargetType::Texture2DArray, 0, 4, 16,
                                                  static_cast<i32>(kLayer), 48u, 32u);

            // The groom half: the same layer, uncleared.
            shadowFramebuffer->AttachDepthTextureArrayLayer(cascades->GetRHIHandle(), kLayer);
            furQuad->Bind();
            RenderCommand::DrawIndexed(furQuad, 6);

            std::array<RHI::Barrier, 2> toSampled{};
            for (u32 i = 0; i < 2u; ++i)
            {
                toSampled[i].Resource = i == 0 ? cascades->GetRHIHandle() : opaqueCopy->GetRHIHandle();
                toSampled[i].Range.BaseMip = 0u;
                toSampled[i].Range.MipCount = 1u;
                toSampled[i].Range.BaseLayer = kLayer;
                toSampled[i].Range.LayerCount = 1u;
                toSampled[i].Before = i == 0 ? RHI::Access::DepthStencilAttachmentWrite : RHI::Access::TransferWrite;
                toSampled[i].After = RHI::Access::ShaderSampleRead;
            }
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span<const RHI::Barrier>{ toSampled });
        });

    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 2u) << "one draw per half";
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u) << "a half's draw dropped silently";
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore) << "the copy or the attach hit a stub";

    std::vector<f32> full;
    std::vector<f32> opaque;
    ASSERT_TRUE(ReadDepthArrayLayer(cascades, kLayer, full)) << "full-layer readback failed";
    ASSERT_TRUE(ReadDepthArrayLayer(opaqueCopy, kLayer, opaque)) << "opaque-copy readback failed";
    ASSERT_EQ(full.size(), static_cast<sizet>(kSize) * kSize);
    ASSERT_EQ(opaque.size(), static_cast<sizet>(kSize) * kSize);

    const auto sample = [&](const std::vector<f32>& layer, u32 x)
    { return layer[static_cast<sizet>(kSize / 2u) * kSize + x]; };
    constexpr u32 kOpaqueOnlyX = kSize / 8;  // NDC -0.75: opaque, no fur
    constexpr u32 kBothX = 3 * kSize / 8;    // NDC -0.25: fur over opaque
    constexpr u32 kFurOnlyX = 5 * kSize / 8; // NDC +0.25: fur, nothing under it
    constexpr u32 kNeitherX = 7 * kSize / 8; // NDC +0.75: cleared

    // The FULL layer holds both halves: the opaque quad survived the groom
    // half, so it was loaded, not cleared.
    EXPECT_NEAR(sample(full, kOpaqueOnlyX), kOpaqueDepth, 1e-4f)
        << "the opaque quad is gone from the full layer: the groom half CLEARED the layer instead of loading it";
    EXPECT_NEAR(sample(full, kBothX), kFurDepth, 1e-4f) << "the fur did not draw over the opaque caster";
    EXPECT_NEAR(sample(full, kFurOnlyX), kFurDepth, 1e-4f) << "the fur is missing from the full layer";
    EXPECT_NEAR(sample(full, kNeitherX), 1.0f, 1e-4f) << "the full layer's uncovered quarter is not the clear value";

    // The COPY holds the opaque half and nothing of the fur.
    EXPECT_NEAR(sample(opaque, kOpaqueOnlyX), kOpaqueDepth, 1e-4f)
        << "the opaque copy does not hold the opaque caster: the copy missed the layer or its depth aspect";
    EXPECT_NEAR(sample(opaque, kBothX), kOpaqueDepth, 1e-4f)
        << "the fur reached the opaque copy: the copy landed after the groom half";
    EXPECT_NEAR(sample(opaque, kFurOnlyX), 1.0f, 1e-4f)
        << "the fur reached the opaque copy where nothing opaque is: the copy landed after the groom half";
}

// A CACHED CASCADE across two frames (#2091), the sequence ShadowRenderPass
// records: frame 1 redraws the static layer (clear, static caster), copies the
// whole layer into the static cache -- a second, comparison-off depth array, at
// its own layer index -- and draws the moving caster over it, uncleared; frame 2
// copies only the moving caster's old texels back from the cache, then draws it
// at its new place. On Vulkan the copies must take the depth aspect of the right
// layers in both directions, land between the draws, and the moving half must
// LOAD the layer. Each failure lands on a sample below: a lost restore leaves
// last frame's mover in the live layer, a cleared moving half loses the static
// caster, a copy of the wrong layer reads a clear.
TEST_F(VulkanPassSuite, ACachedCascadeRestoresItsStaticLayerUnderTheMovingCasters)
{
    constexpr u32 kSize = 64;
    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    auto shadowShader = Shader::Create("assets/shaders/ShadowDepth.glsl");
    ASSERT_TRUE(shadowShader);
    ASSERT_EQ(shadowShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    ShaderBindingLayout::CameraUBO cameraData{};
    cameraData.ViewProjection = glm::mat4(1.0f);
    cameraData.View = glm::mat4(1.0f);
    cameraData.Projection = glm::mat4(1.0f);
    cameraData.PrevViewProjection = glm::mat4(1.0f);
    auto cameraUbo = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());
    const InstanceData identityInstance{};
    auto instanceSSBO = StorageBuffer::Create(sizeof(InstanceData), ShaderBindingLayout::SSBO_INSTANCE_DATA);
    instanceSSBO->SetData(&identityInstance, sizeof(identityInstance));
    instanceSSBO->Bind();

    // The static caster covers the left half at 0.5. The mover, nearer at
    // 0.25, covers the second quarter in frame 1 and the fourth in frame 2.
    constexpr f32 kStaticDepth = 0.5f;
    constexpr f32 kMoverDepth = 0.25f;
    auto staticQuad = MakeV1Quad(-1.0f, 0.0f, -1.0f, 1.0f, kStaticDepth);
    auto moverBefore = MakeV1Quad(-0.5f, 0.0f, -1.0f, 1.0f, kMoverDepth);
    auto moverAfter = MakeV1Quad(0.5f, 1.0f, -1.0f, 1.0f, kMoverDepth);
    ASSERT_TRUE(staticQuad && moverBefore && moverAfter);

    Texture2DArraySpecification liveSpec;
    liveSpec.Width = kSize;
    liveSpec.Height = kSize;
    liveSpec.Layers = 4;
    liveSpec.Format = Texture2DArrayFormat::DEPTH_COMPONENT32F;
    liveSpec.DepthComparisonMode = true;
    Texture2DArraySpecification cacheSpec = liveSpec;
    cacheSpec.Layers = 3; // cascades 1-3, cascade c at layer c - 1
    cacheSpec.DepthComparisonMode = false;
    auto cascades = Texture2DArray::Create(liveSpec);
    auto staticCache = Texture2DArray::Create(cacheSpec);
    ASSERT_TRUE(cascades && staticCache);

    FramebufferSpecification shadowSpec;
    shadowSpec.Width = kSize;
    shadowSpec.Height = kSize;
    shadowSpec.Attachments = { FramebufferTextureFormat::ShadowDepth };
    Ref<Framebuffer> shadowFramebuffer = Framebuffer::Create(shadowSpec);
    ASSERT_TRUE(shadowFramebuffer);

    constexpr u32 kCascade = 2u;
    constexpr u32 kCacheLayer = kCascade - 1u;
    const auto beginShadowState = [&]()
    {
        shadowFramebuffer->Bind();
        RenderCommand::SetViewport(0, 0, kSize, kSize);
        RenderCommand::SetBlendState(false);
        RenderCommand::DisableCulling();
        RenderCommand::SetDepthTest(true);
        RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
        RenderCommand::SetDepthMask(true);
        shadowShader->Bind();
    };
    const auto toSampled = [&]()
    {
        std::array<RHI::Barrier, 2> barriers{};
        for (u32 i = 0; i < 2u; ++i)
        {
            barriers[i].Resource = i == 0 ? cascades->GetRHIHandle() : staticCache->GetRHIHandle();
            barriers[i].Range.BaseMip = 0u;
            barriers[i].Range.MipCount = 1u;
            barriers[i].Range.BaseLayer = i == 0 ? kCascade : kCacheLayer;
            barriers[i].Range.LayerCount = 1u;
            barriers[i].Before = i == 0 ? RHI::Access::DepthStencilAttachmentWrite : RHI::Access::TransferWrite;
            barriers[i].After = RHI::Access::ShaderSampleRead;
        }
        api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span<const RHI::Barrier>{ barriers });
    };

    // Frame 1: the static layer is redrawn and stored, the mover drawn over it.
    VulkanFrameArena::Get().BeginFrame(0);
    SubmitFrame(
        [&]()
        {
            beginShadowState();
            shadowFramebuffer->AttachDepthTextureArrayLayer(cascades->GetRHIHandle(), kCascade);
            RenderCommand::ClearDepthOnly();
            staticQuad->Bind();
            RenderCommand::DrawIndexed(staticQuad, 6);
            RenderCommand::CopyImageSubDataRegion(cascades->GetRHIHandle(), RendererAPI::TextureTargetType::Texture2DArray, 0,
                                                  0, 0, static_cast<i32>(kCascade), staticCache->GetRHIHandle(),
                                                  RendererAPI::TextureTargetType::Texture2DArray, 0, 0, 0,
                                                  static_cast<i32>(kCacheLayer), kSize, kSize);
            shadowFramebuffer->AttachDepthTextureArrayLayer(cascades->GetRHIHandle(), kCascade);
            moverBefore->Bind();
            RenderCommand::DrawIndexed(moverBefore, 6);
            toSampled();
        });

    const auto sample = [&](const std::vector<f32>& layer, u32 x)
    { return layer[static_cast<sizet>(kSize / 2u) * kSize + x]; };
    constexpr u32 kStaticOnlyX = kSize / 8;   // NDC -0.75: static, never a mover
    constexpr u32 kOldMoverX = 3 * kSize / 8; // NDC -0.25: static under frame 1's mover
    constexpr u32 kEmptyX = 5 * kSize / 8;    // NDC +0.25: nothing
    constexpr u32 kNewMoverX = 7 * kSize / 8; // NDC +0.75: frame 2's mover

    // Frame 1 is checked before frame 2 opens a recording (which resets the
    // dropped-draw tally) and before the restore overwrites its texels: the old
    // footprint already holds kStaticDepth, so frame 2's samples alone cannot
    // tell a restore that removed the mover from a mover that never drew.
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u) << "a frame-1 draw dropped silently";
    {
        std::vector<f32> frame1;
        ASSERT_TRUE(ReadDepthArrayLayer(cascades, kCascade, frame1)) << "frame-1 live-layer readback failed";
        ASSERT_EQ(frame1.size(), static_cast<sizet>(kSize) * kSize);
        EXPECT_NEAR(sample(frame1, kStaticOnlyX), kStaticDepth, 1e-4f) << "frame 1's static caster did not draw";
        EXPECT_NEAR(sample(frame1, kOldMoverX), kMoverDepth, 1e-4f)
            << "frame 1's mover is not in the live layer: it did not draw, or a later clear removed it";
        EXPECT_NEAR(sample(frame1, kNewMoverX), 1.0f, 1e-4f) << "frame 1's uncovered quarter is not the clear value";
    }

    // Frame 2: the mover's old texels (the second quarter, x 16-31) come back
    // from the cache; the mover draws at its new place, uncleared.
    VulkanFrameArena::Get().BeginFrame(1);
    SubmitFrame(
        [&]()
        {
            beginShadowState();
            RenderCommand::CopyImageSubDataRegion(staticCache->GetRHIHandle(), RendererAPI::TextureTargetType::Texture2DArray,
                                                  0, 16, 0, static_cast<i32>(kCacheLayer), cascades->GetRHIHandle(),
                                                  RendererAPI::TextureTargetType::Texture2DArray, 0, 16, 0,
                                                  static_cast<i32>(kCascade), 16u, kSize);
            shadowFramebuffer->AttachDepthTextureArrayLayer(cascades->GetRHIHandle(), kCascade);
            moverAfter->Bind();
            RenderCommand::DrawIndexed(moverAfter, 6);
            toSampled();
        });

    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u) << "a frame-2 draw dropped silently";
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore) << "a copy or an attach hit a stub";

    std::vector<f32> live;
    std::vector<f32> cache;
    ASSERT_TRUE(ReadDepthArrayLayer(cascades, kCascade, live)) << "live-layer readback failed";
    ASSERT_TRUE(ReadDepthArrayLayer(staticCache, kCacheLayer, cache)) << "static-cache readback failed";
    ASSERT_EQ(live.size(), static_cast<sizet>(kSize) * kSize);
    ASSERT_EQ(cache.size(), static_cast<sizet>(kSize) * kSize);

    EXPECT_NEAR(sample(live, kStaticOnlyX), kStaticDepth, 1e-4f)
        << "the static caster is gone from the live layer: a moving half cleared it instead of loading it";
    EXPECT_NEAR(sample(live, kOldMoverX), kStaticDepth, 1e-4f)
        << "frame 1's mover is still in the live layer: the restore copy missed its texels or landed after the draw";
    EXPECT_NEAR(sample(live, kEmptyX), 1.0f, 1e-4f) << "the uncovered quarter is not the clear value";
    EXPECT_NEAR(sample(live, kNewMoverX), kMoverDepth, 1e-4f) << "frame 2's mover did not draw";

    // The cache holds the static caster alone: stored before the mover drew.
    EXPECT_NEAR(sample(cache, kStaticOnlyX), kStaticDepth, 1e-4f) << "the store missed the layer or its depth aspect";
    EXPECT_NEAR(sample(cache, kOldMoverX), kStaticDepth, 1e-4f) << "the mover reached the cache: the store landed late";
    EXPECT_NEAR(sample(cache, kNewMoverX), 1.0f, 1e-4f) << "the cache is not the cleared static layer";
}

// The production shape since #1533: the opaque copy lives in the UPPER layers of
// the same depth array (ShadowMap::OPAQUE_CSM_LAYER_BASE), so the copy's source
// and destination are one image. Two cascades draw their opaque casters, one is
// copied into its upper layer, and the grooms draw on top. Beyond the contents
// -- the copy holds the opaque half, the cascade both halves, the cascade that
// was never copied its own caster -- the copy must synchronise against every
// layer it touches: after a region copy the backend settles the whole
// destination image, and with source and destination one image that includes
// layers last written as depth attachments. The settle once scoped them to the
// copy alone, a write-after-write hazard per frame under synchronization
// validation (14,217 of them in a live Vulkan session of the dog). TearDown
// counts validation errors.
TEST_F(VulkanPassSuite, AGroomCascadeCopiesItsOpaqueHalfIntoItsOwnArraysUpperLayer)
{
    constexpr u32 kSize = 64;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    auto shadowShader = Shader::Create("assets/shaders/ShadowDepth.glsl");
    ASSERT_TRUE(shadowShader);
    ASSERT_EQ(shadowShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    ShaderBindingLayout::CameraUBO cameraData{};
    cameraData.ViewProjection = glm::mat4(1.0f);
    cameraData.View = glm::mat4(1.0f);
    cameraData.Projection = glm::mat4(1.0f);
    cameraData.PrevViewProjection = glm::mat4(1.0f);
    auto cameraUbo = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());
    const InstanceData identityInstance{};
    auto instanceSSBO = StorageBuffer::Create(sizeof(InstanceData), ShaderBindingLayout::SSBO_INSTANCE_DATA);
    instanceSSBO->SetData(&identityInstance, sizeof(identityInstance));
    instanceSSBO->Bind();

    constexpr f32 kOtherCascadeDepth = 0.7f;
    constexpr f32 kOpaqueDepth = 0.5f;
    constexpr f32 kFurDepth = 0.25f;
    auto otherQuad = MakeV1Quad(-1.0f, 1.0f, -1.0f, 1.0f, kOtherCascadeDepth);
    auto opaqueQuad = MakeV1Quad(-1.0f, 0.0f, -1.0f, 1.0f, kOpaqueDepth);
    auto furQuad = MakeV1Quad(-0.5f, 0.5f, -1.0f, 1.0f, kFurDepth);
    ASSERT_TRUE(otherQuad && opaqueQuad && furQuad);

    // Cascades 0 and 1, and their opaque layers 2 and 3.
    constexpr u32 kOpaqueBase = 2u;
    Texture2DArraySpecification arraySpec;
    arraySpec.Width = kSize;
    arraySpec.Height = kSize;
    arraySpec.Layers = 4;
    arraySpec.Format = Texture2DArrayFormat::DEPTH_COMPONENT32F;
    arraySpec.DepthComparisonMode = true;
    auto cascades = Texture2DArray::Create(arraySpec);
    ASSERT_TRUE(cascades);

    FramebufferSpecification shadowSpec;
    shadowSpec.Width = kSize;
    shadowSpec.Height = kSize;
    shadowSpec.Attachments = { FramebufferTextureFormat::ShadowDepth };
    Ref<Framebuffer> shadowFramebuffer = Framebuffer::Create(shadowSpec);
    ASSERT_TRUE(shadowFramebuffer);

    constexpr u32 kOther = 0u;
    constexpr u32 kLayer = 1u;
    SubmitFrame(
        [&]()
        {
            shadowFramebuffer->Bind();
            RenderCommand::SetViewport(0, 0, kSize, kSize);
            RenderCommand::SetBlendState(false);
            RenderCommand::DisableCulling();
            RenderCommand::SetDepthTest(true);
            RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
            RenderCommand::SetDepthMask(true);
            shadowShader->Bind();

            // The other cascade's opaque casters: written, never copied here.
            shadowFramebuffer->AttachDepthTextureArrayLayer(cascades->GetRHIHandle(), kOther);
            RenderCommand::ClearDepthOnly();
            otherQuad->Bind();
            RenderCommand::DrawIndexed(otherQuad, 6);

            // This cascade's opaque half, its copy into its upper layer, then
            // the groom half on top, uncleared.
            shadowFramebuffer->AttachDepthTextureArrayLayer(cascades->GetRHIHandle(), kLayer);
            RenderCommand::ClearDepthOnly();
            opaqueQuad->Bind();
            RenderCommand::DrawIndexed(opaqueQuad, 6);
            RenderCommand::CopyImageSubDataRegion(cascades->GetRHIHandle(), RendererAPI::TextureTargetType::Texture2DArray,
                                                  0, 4, 16, static_cast<i32>(kLayer), cascades->GetRHIHandle(),
                                                  RendererAPI::TextureTargetType::Texture2DArray, 0, 4, 16,
                                                  static_cast<i32>(kLayer + kOpaqueBase), 48u, 32u);
            shadowFramebuffer->AttachDepthTextureArrayLayer(cascades->GetRHIHandle(), kLayer);
            furQuad->Bind();
            RenderCommand::DrawIndexed(furQuad, 6);

            std::array<RHI::Barrier, 2> toSampled{};
            for (u32 i = 0; i < 2u; ++i)
            {
                toSampled[i].Resource = cascades->GetRHIHandle();
                toSampled[i].Range.BaseMip = 0u;
                toSampled[i].Range.MipCount = 1u;
                toSampled[i].Range.BaseLayer = i == 0 ? kOther : kLayer;
                toSampled[i].Range.LayerCount = 1u;
                toSampled[i].Before = RHI::Access::DepthStencilAttachmentWrite;
                toSampled[i].After = RHI::Access::ShaderSampleRead;
            }
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span<const RHI::Barrier>{ toSampled });
        });

    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 3u) << "one draw for the other cascade, one per half";
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u) << "a draw dropped silently";
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore) << "the copy or the attach hit a stub";

    std::vector<f32> other;
    std::vector<f32> full;
    std::vector<f32> opaque;
    ASSERT_TRUE(ReadDepthArrayLayer(cascades, kOther, other)) << "other-cascade readback failed";
    ASSERT_TRUE(ReadDepthArrayLayer(cascades, kLayer, full)) << "full-layer readback failed";
    ASSERT_TRUE(ReadDepthArrayLayer(cascades, kLayer + kOpaqueBase, opaque)) << "opaque-layer readback failed";

    const auto sample = [&](const std::vector<f32>& layer, u32 x)
    { return layer[static_cast<sizet>(kSize / 2u) * kSize + x]; };
    constexpr u32 kOpaqueOnlyX = kSize / 8;  // NDC -0.75: opaque, no fur
    constexpr u32 kBothX = 3 * kSize / 8;    // NDC -0.25: fur over opaque
    constexpr u32 kFurOnlyX = 5 * kSize / 8; // NDC +0.25: fur, nothing under it

    EXPECT_NEAR(sample(other, kOpaqueOnlyX), kOtherCascadeDepth, 1e-4f)
        << "the cascade that was never copied lost its caster";
    EXPECT_NEAR(sample(full, kOpaqueOnlyX), kOpaqueDepth, 1e-4f) << "the groom half cleared the cascade";
    EXPECT_NEAR(sample(full, kBothX), kFurDepth, 1e-4f) << "the fur did not draw over the opaque caster";
    EXPECT_NEAR(sample(opaque, kOpaqueOnlyX), kOpaqueDepth, 1e-4f)
        << "the opaque layer does not hold the opaque caster";
    EXPECT_NEAR(sample(opaque, kBothX), kOpaqueDepth, 1e-4f)
        << "the fur reached the opaque layer: the copy landed after the groom half";
    EXPECT_NEAR(sample(opaque, kFurOnlyX), 1.0f, 1e-4f)
        << "the fur reached the opaque layer where nothing opaque is";
}

// =============================================================================
// The INSTANCED skinned draw (#1031).
//
// Until #1031, DrawMeshInstancedCommand::isAnimatedMesh could never be true:
// CommandBucket::BatchCommands skipped every animated draw, so a skinned
// mesh with instanceCount > 1 had never executed on
// ANY backend, and #1031 is what lights it up. It is verified on GL by
// SkinnedCrowdBatchingVisualEvidenceTest; this is its Vulkan half, and Vulkan
// is where the combination is least obviously safe, because the skinned
// shaders do not read vertex attributes there at all.
//
// The two things that have to hold at once are pulled from DIFFERENT indices,
// which is the whole point:
//
//   * the BONE stream on pull binding 63 is per-VERTEX (gl_VertexIndex), unlike
//     foliage's stream 1 which is per-instance — so FoliageInstancePullDraws-
//     ThreeTintedCards does not cover this shape;
//   * the per-instance transform comes from SSBO 15 by gl_InstanceIndex.
//
// One quad spanning x in [-0.25, 0.25] is skinned by BONE 1 (a -0.5 x
// translation) and drawn with instanceCount 2: instance 0 at identity, instance
// 1 translated +1.0 in x. Correct output puts depth at NDC -0.5 and +0.5 and
// leaves NDC 0 clear, and each failure mode lands somewhere else:
//
//   * an ignored instanceCount, or every instance reading instances[0], leaves
//     the RIGHT sample at the clear value;
//   * a dropped bone stream reads bone id 0 (identity), which leaves instance 0
//     straddling the CENTRE sample and moves instance 1 off the right sample.
// =============================================================================
TEST_F(VulkanPassSuite, SkinnedInstancedDrawPlacesEveryInstanceWithItsOwnTransform)
{
    constexpr u32 kSize = 64;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    auto skinnedShader = Shader::Create("assets/shaders/ShadowDepthSkinned.glsl");
    ASSERT_TRUE(skinnedShader);
    ASSERT_EQ(skinnedShader->GetCompilationStatus(), ShaderCompilationStatus::Ready)
        << "ShadowDepthSkinned.glsl must compile through shaderc (V1 + V2 two-stream pull)";

    ShaderBindingLayout::CameraUBO cameraData{};
    cameraData.ViewProjection = glm::mat4(1.0f);
    cameraData.View = glm::mat4(1.0f);
    cameraData.Projection = glm::mat4(1.0f);
    cameraData.PrevViewProjection = glm::mat4(1.0f);
    auto cameraUbo = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());

    // TWO instances, the batched shape. Identity and a +1.0 x translation, so
    // the two land in different halves and reading the wrong entry is visible
    // rather than merely suspicious.
    std::array<InstanceData, 2> instances{};
    instances[0].Transform = glm::mat4(1.0f);
    instances[0].Normal = glm::mat4(1.0f);
    instances[0].PrevTransform = glm::mat4(1.0f);
    instances[1].Transform = glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 0.0f, 0.0f));
    instances[1].Normal = glm::mat4(1.0f);
    instances[1].PrevTransform = instances[1].Transform;
    auto instanceSSBO = StorageBuffer::Create(static_cast<u32>(sizeof(instances)),
                                              ShaderBindingLayout::SSBO_INSTANCE_DATA);
    instanceSSBO->SetData(instances.data(), static_cast<u32>(sizeof(instances)));
    instanceSSBO->Bind();

    // One palette for BOTH instances — which is exactly what a batched skinned
    // draw uploads, and why #1031 only groups draws whose palettes are
    // byte-identical. Entry 0 is identity (what a dropped bone stream selects);
    // entry 1 shifts the quad half a screen left.
    std::vector<glm::mat4> bonePalette(ShaderBindingLayout::AnimationUBO::MAX_BONES, glm::mat4(1.0f));
    bonePalette[1] = glm::translate(glm::mat4(1.0f), glm::vec3(-0.5f, 0.0f, 0.0f));
    auto boneUbo = UniformBuffer::Create(static_cast<u32>(bonePalette.size() * sizeof(glm::mat4)),
                                         ShaderBindingLayout::UBO_ANIMATION);
    boneUbo->SetData(bonePalette.data(), static_cast<u32>(bonePalette.size() * sizeof(glm::mat4)));

    constexpr f32 kQuadDepth = 0.5f;
    auto skinnedQuad = MakeV1Quad(-0.25f, 0.25f, -1.0f, 1.0f, kQuadDepth);
    ASSERT_TRUE(skinnedQuad);
    AddBoneStream(skinnedQuad, 4u, 1u);

    Texture2DArraySpecification arraySpec;
    arraySpec.Width = kSize;
    arraySpec.Height = kSize;
    arraySpec.Layers = 1;
    arraySpec.Format = Texture2DArrayFormat::DEPTH_COMPONENT32F;
    arraySpec.DepthComparisonMode = true;
    auto target = Texture2DArray::Create(arraySpec);
    ASSERT_TRUE(target);

    FramebufferSpecification shadowSpec;
    shadowSpec.Width = kSize;
    shadowSpec.Height = kSize;
    shadowSpec.Attachments = { FramebufferTextureFormat::ShadowDepth };
    Ref<Framebuffer> shadowFramebuffer = Framebuffer::Create(shadowSpec);
    ASSERT_TRUE(shadowFramebuffer);

    SubmitFrame(
        [&]()
        {
            shadowFramebuffer->Bind();
            RenderCommand::SetViewport(0, 0, kSize, kSize);
            RenderCommand::SetBlendState(false);
            // Raw clip-space quads with no projection seam applied — same
            // reason the cascade tenant above disables culling.
            RenderCommand::DisableCulling();
            RenderCommand::SetDepthTest(true);
            RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
            RenderCommand::SetDepthMask(true);

            shadowFramebuffer->AttachDepthTextureArrayLayer(target->GetRHIHandle(), 0u);
            RenderCommand::ClearDepthOnly();
            skinnedShader->Bind();
            skinnedQuad->Bind();
            RenderCommand::DrawIndexedInstanced(skinnedQuad, 6, 2);

            RHI::Barrier toSampled{};
            toSampled.Resource = target->GetRHIHandle();
            toSampled.Range.BaseMip = 0u;
            toSampled.Range.MipCount = 1u;
            toSampled.Range.BaseLayer = 0u;
            toSampled.Range.LayerCount = 1u;
            toSampled.Before = RHI::Access::DepthStencilAttachmentWrite;
            toSampled.After = RHI::Access::ShaderSampleRead;
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span<const RHI::Barrier>{ &toSampled, 1 });
        });

    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 1u) << "ONE instanced draw, not one per instance";
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u) << "the instanced skinned draw was dropped silently";
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore) << "the instanced skinned draw hit a stub";

    std::vector<f32> depth;
    ASSERT_TRUE(ReadDepthArrayLayer(target, 0u, depth)) << "depth readback failed";
    ASSERT_EQ(depth.size(), static_cast<sizet>(kSize) * kSize);

    const auto sample = [&](u32 x, u32 y)
    { return depth[static_cast<sizet>(y) * kSize + x]; };
    constexpr u32 kRow = kSize / 2;
    constexpr u32 kLeftX = kSize / 4;      // NDC -0.5: instance 0, skinned left
    constexpr u32 kRightX = 3 * kSize / 4; // NDC +0.5: instance 1, skinned left then moved right
    constexpr u32 kCentreX = kSize / 2;    // NDC  0.0: the gap the bone translation opens

    EXPECT_NEAR(sample(kLeftX, kRow), kQuadDepth, 1e-4f)
        << "instance 0 is missing from its own half — the first instance of a skinned instanced draw did "
           "not render";
    EXPECT_NEAR(sample(kRightX, kRow), kQuadDepth, 1e-4f)
        << "instance 1 is missing — either instanceCount never reached vkCmdDrawIndexed, or every "
           "instance read instances[0] instead of instances[gl_InstanceIndex]";
    EXPECT_NEAR(sample(kCentreX, kRow), 1.0f, 1e-4f)
        << "the centre must stay at the clear value — bone 1's -0.5 x translation opens this gap, so a "
           "bone stream that never arrived on pull binding 63 (bone id 0, identity) paints exactly here";
}

// Both triangles are centred in model space. With one hardware instance the
// right triangle only appears if vertex block 1 reads transform 1 (#2030).
TEST_F(VulkanPassSuite, FarFieldDepthPrepassReadsEachVertexBlockTransform)
{
    constexpr u32 size = 64;
    VulkanFrameArena::Get().BeginFrame(0);
    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    auto shader = Shader::Create("assets/shaders/DepthPrepass.glsl");
    ASSERT_TRUE(shader);
    ASSERT_EQ(shader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    ShaderBindingLayout::CameraUBO camera{};
    camera.ViewProjection = RHI::AdjustProjectionForBackend(glm::mat4(1.0f));
    EXPECT_FLOAT_EQ(RHI::WindowSpaceFrontFaceSign(), -1.0f);
    EXPECT_FLOAT_EQ(RHI::NdcToWindowDepthScaleBias().x, 1.0f);
    EXPECT_FLOAT_EQ(RHI::NdcToWindowDepthScaleBias().y, 0.0f);
    auto cameraBuffer = UniformBuffer::Create(sizeof(camera), ShaderBindingLayout::UBO_CAMERA);
    cameraBuffer->SetData(&camera, sizeof(camera));

    std::array<InstanceData, 2> sections{};
    sections[0].CrowdPose.z = 2; // four vertices per block
    sections[0].Transform[3].x = -0.5f;
    sections[1].Transform[3].x = 0.5f;
    auto transforms = StorageBuffer::Create(sizeof(sections), ShaderBindingLayout::SSBO_INSTANCE_DATA);
    transforms->SetData(sections.data(), sizeof(sections));
    transforms->Bind();

    std::array<Vertex, 8> vertices{};
    for (u32 base : { 0u, 4u })
    {
        vertices[base].Position = { -0.25f, -0.5f, 0.5f };
        vertices[base + 1].Position = { 0.25f, -0.5f, 0.5f };
        vertices[base + 2].Position = { 0.0f, 0.5f, 0.5f };
    }
    u32 indices[]{ 0, 1, 2, 4, 5, 6 };
    auto vao = VertexArray::Create();
    auto vb = VertexBuffer::Create(static_cast<const void*>(vertices.data()), sizeof(vertices));
    vb->SetLayout(Vertex::GetLayout());
    vao->AddVertexBuffer(vb);
    vao->SetIndexBuffer(IndexBuffer::Create(indices, 6));
    FramebufferSpecification spec;
    spec.Width = spec.Height = size;
    spec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::Depth };
    auto target = Framebuffer::Create(spec);
    ASSERT_TRUE(target);
    SubmitFrame([&]
                {
        target->Bind();
        RenderCommand::SetViewport(0, 0, size, size);
        RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
        RenderCommand::Clear();
        RenderCommand::SetBlendState(false);
        RenderCommand::DisableCulling();
        RenderCommand::SetDepthTest(true);
        RenderCommand::SetDepthMask(true);
        RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
        shader->Bind();
        vao->Bind();
        RenderCommand::DrawIndexedInstanced(vao, 6, 1);
        RHI::Barrier barrier{};
        barrier.Resource = target->GetColorAttachmentHandle(0);
        barrier.Before = RHI::Access::ColorAttachmentWrite;
        barrier.After = RHI::Access::ShaderSampleRead;
        api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &barrier, 1 }); });
    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 1u);
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);
    TArray64<u8> rgba;
    auto* output = static_cast<VulkanFramebuffer*>(target.Raw());
    ASSERT_TRUE(output->GetColorAttachmentImage(0));
    ASSERT_TRUE(output->GetColorAttachmentImage(0)->GetData(rgba, 0));
    ASSERT_EQ(rgba.Num(), size * size * 4);
    constexpr u32 middle = size * size / 2;
    EXPECT_EQ(rgba[4 * (middle + size / 4)], 255u);
    EXPECT_EQ(rgba[4 * (middle + size / 2)], 0u);
    EXPECT_EQ(rgba[4 * (middle + 3 * size / 4)], 255u);
}

// =============================================================================
// PLANAR REFLECTION: the mirror camera through the Y-flip seam
// =============================================================================
//
// PlanarReflectionRenderPass swaps the GLOBAL camera to a mirrored one (oblique
// near-clip included) and overrides the front winding to Clockwise for the
// replay. On Vulkan that composes with TWO backend conventions at once:
//   * the A8 projection seam (RHI::AdjustProjectionForBackend) negates clip y
//     for EVERY rasterizer-consumed matrix, the mirror camera's included;
//   * the A1 winding half — VulkanPipelineBuilder translates the RECORDED GL
//     winding to its OPPOSITE VkFrontFace, so the pass-local Clockwise
//     override must flip WITH the seam, not against it.
// Get either wrong and the reflection lands in the wrong half of the screen or
// is culled outright. This tenant pins both.
//
// Configuration chosen so "the mirror is the vertical mirror" is EXACT rather
// than approximate: the camera sits ON the reflection plane (y = 0) looking
// horizontally, which makes the mirrored view the y-negation of the direct one
// in view space — and MakeObliqueProjection only rewrites the clip-Z row, so
// the XY layout is untouched by the oblique clip. An asymmetric caster (upper
// LEFT, off-centre in both axes) makes every wrong composition — a missing
// flip, a doubled flip, a transposed one — land somewhere the assertion sees.
//
// Both renders target LAYERS of one depth array through the item-11 layered
// path, so the coverage readback is the same helper and the two images cannot
// differ by anything but the camera + winding.
TEST_F(VulkanPassSuite, PlanarReflectionMirrorCameraProducesTheVerticallyMirroredImage)
{
    constexpr u32 kSize = 64;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    auto depthShader = Shader::Create("assets/shaders/ShadowDepth.glsl");
    ASSERT_TRUE(depthShader);
    ASSERT_EQ(depthShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    // Camera ON the plane, looking down -z with +y up.
    const glm::vec3 cameraPosition{ 0.0f, 0.0f, 3.0f };
    const glm::mat4 view = glm::lookAt(cameraPosition, glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    const glm::mat4 projection = glm::perspective(glm::radians(60.0f), 1.0f, 0.1f, 100.0f);
    const glm::vec4 waterPlane{ 0.0f, 1.0f, 0.0f, 0.0f };
    const auto mirror = PlanarReflection::BuildReflectionMatrices(view, projection, cameraPosition, waterPlane);

    const InstanceData identityInstance{};
    auto instanceSSBO = StorageBuffer::Create(sizeof(InstanceData), ShaderBindingLayout::SSBO_INSTANCE_DATA);
    instanceSSBO->SetData(&identityInstance, sizeof(identityInstance));
    instanceSSBO->Bind();

    auto cameraUbo = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    const auto uploadCamera = [&](const glm::mat4& viewMatrix, const glm::mat4& viewProjection)
    {
        // Byte-for-byte what CommandDispatch::UploadCameraUBO writes for the
        // mirror camera (the pass's own path): the stored matrices stay
        // GL-convention, the GPU-visible copies go through the A8 seam.
        ShaderBindingLayout::CameraUBO cameraData{};
        cameraData.ViewProjection = RHI::AdjustProjectionForBackend(viewProjection);
        cameraData.View = viewMatrix;
        cameraData.Projection = RHI::AdjustProjectionForBackend(projection);
        cameraData.PrevViewProjection = cameraData.ViewProjection;
        cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());
    };

    // The asymmetric caster: a quad ABOVE the water, offset LEFT, entirely
    // inside the direct view's upper-left quadrant.
    auto caster = MakeV1Quad(-0.9f, -0.1f, 0.3f, 0.9f, 0.0f);
    ASSERT_TRUE(caster);

    // Four renders of ONE caster into four layers of one depth array. The pairs
    // isolate the two halves of the composition from each other:
    //   0/1 = direct / mirror with culling OFF  -> the A8 projection half
    //   2/3 = the same two with culling ON      -> the A1 winding half
    // so a failure names which half broke instead of just "nothing drew".
    constexpr u32 kDirectNoCull = 0;
    constexpr u32 kMirrorNoCull = 1;
    constexpr u32 kDirectCulledCCW = 2;
    constexpr u32 kDirectCulledCW = 3;
    constexpr u32 kMirrorCulledCCW = 4;
    constexpr u32 kMirrorCulledCW = 5;
    constexpr u32 kLayers = 6;

    Texture2DArraySpecification arraySpec;
    arraySpec.Width = kSize;
    arraySpec.Height = kSize;
    arraySpec.Layers = kLayers;
    arraySpec.Format = Texture2DArrayFormat::DEPTH_COMPONENT32F;
    auto images = Texture2DArray::Create(arraySpec);
    ASSERT_TRUE(images);

    FramebufferSpecification depthSpec;
    depthSpec.Width = kSize;
    depthSpec.Height = kSize;
    depthSpec.Attachments = { FramebufferTextureFormat::ShadowDepth };
    Ref<Framebuffer> depthFramebuffer = Framebuffer::Create(depthSpec);
    ASSERT_TRUE(depthFramebuffer);

    SubmitFrame(
        [&]()
        {
            depthFramebuffer->Bind();
            RenderCommand::SetViewport(0, 0, kSize, kSize);
            RenderCommand::SetBlendState(false);
            RenderCommand::SetDepthTest(true);
            RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
            RenderCommand::SetDepthMask(true);
            depthShader->Bind();

            const auto renderInto = [&](u32 layer, const glm::mat4& viewMatrix, const glm::mat4& viewProjection,
                                        bool culling, RHI::FrontFace winding)
            {
                if (culling)
                {
                    RenderCommand::EnableCulling();
                    RenderCommand::SetCullFace(RHI::CullMode::Back);
                }
                else
                {
                    RenderCommand::DisableCulling();
                }
                RenderCommand::SetFrontFace(winding);
                uploadCamera(viewMatrix, viewProjection);
                depthFramebuffer->AttachDepthTextureArrayLayer(images->GetRHIHandle(), layer);
                RenderCommand::ClearDepthOnly();
                caster->Bind();
                RenderCommand::DrawIndexed(caster, 6);
            };

            renderInto(kDirectNoCull, view, projection * view, false, RHI::FrontFace::CounterClockwise);
            renderInto(kMirrorNoCull, mirror.MirrorView, mirror.ViewProjection, false,
                       RHI::FrontFace::CounterClockwise);
            // Both windings under culling, for both cameras: a triangle is
            // either front or back, so the PAIR is a complete statement — one
            // of each pair must survive and the other must vanish. Asserting
            // WHICH one is what pins the A1 composition; asserting only
            // "something survived" would pass with the flip inverted.
            renderInto(kDirectCulledCCW, view, projection * view, true, RHI::FrontFace::CounterClockwise);
            renderInto(kDirectCulledCW, view, projection * view, true, RHI::FrontFace::Clockwise);
            renderInto(kMirrorCulledCCW, mirror.MirrorView, mirror.ViewProjection, true,
                       RHI::FrontFace::CounterClockwise);
            // A reflection reverses handedness, so the replay declares CW the
            // front winding — PlanarReflectionRenderPass's exact call.
            renderInto(kMirrorCulledCW, mirror.MirrorView, mirror.ViewProjection, true,
                       RHI::FrontFace::Clockwise);
            RenderCommand::DisableCulling();
            RenderCommand::SetFrontFace(RHI::FrontFace::CounterClockwise);

            std::array<RHI::Barrier, kLayers> toSampled{};
            for (u32 layer = 0; layer < kLayers; ++layer)
            {
                toSampled[layer].Resource = images->GetRHIHandle();
                toSampled[layer].Range.BaseMip = 0u;
                toSampled[layer].Range.MipCount = 1u;
                toSampled[layer].Range.BaseLayer = layer;
                toSampled[layer].Range.LayerCount = 1u;
                toSampled[layer].Before = RHI::Access::DepthStencilAttachmentWrite;
                toSampled[layer].After = RHI::Access::ShaderSampleRead;
            }
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span<const RHI::Barrier>{ toSampled });
        });

    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), kLayers);
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore);

    std::array<std::vector<f32>, kLayers> layers;
    for (u32 layer = 0; layer < kLayers; ++layer)
    {
        ASSERT_TRUE(ReadDepthArrayLayer(images, layer, layers[layer])) << "layer " << layer << " readback failed";
        ASSERT_EQ(layers[layer].size(), static_cast<sizet>(kSize) * kSize);
    }

    // Coverage, not depth: the oblique near-clip rewrites the clip-Z row, so
    // the mirror's depth VALUES are deliberately warped while its XY footprint
    // is the exact mirror.
    const auto covered = [&](u32 layer, u32 x, u32 y)
    { return layers[layer][static_cast<sizet>(y) * kSize + x] < 0.999f; };
    const auto coveredCount = [&](u32 layer)
    {
        u32 count = 0;
        for (u32 y = 0; y < kSize; ++y)
            for (u32 x = 0; x < kSize; ++x)
                count += covered(layer, x, y) ? 1u : 0u;
        return count;
    };

    // Baseline: the direct render must draw SOMETHING, or every comparison
    // below is vacuous.
    // The caster projects to roughly 15 x 11 texels at this camera; anything
    // above ~100 covered texels means the quad really rasterized.
    constexpr u32 kMinCoverage = 100u;
    EXPECT_GT(coveredCount(kDirectNoCull), kMinCoverage) << "the direct render drew nothing";
    EXPECT_GT(coveredCount(kMirrorNoCull), kMinCoverage) << "the mirror render drew nothing";

    // Where the caster landed pins the A8 half INDEPENDENTLY of the mirror
    // comparison (which is symmetric and would pass with or without the flip).
    // The caster is ABOVE the plane and the camera looks horizontally, so a
    // seam-flipped matrix puts it in the FIRST half of memory: Vulkan's memory
    // row 0 is ndc_y = -1, and the flip sends world +y to negative ndc_y.
    u32 directMinRow = kSize;
    u32 directMaxRow = 0;
    for (u32 y = 0; y < kSize; ++y)
        for (u32 x = 0; x < kSize; ++x)
            if (covered(kDirectNoCull, x, y))
            {
                directMinRow = std::min(directMinRow, y);
                directMaxRow = std::max(directMaxRow, y);
            }
    EXPECT_LT(directMaxRow, kSize / 2u)
        << "the caster occupies rows " << directMinRow << ".." << directMaxRow
        << "; above the horizon must mean the FIRST half of memory, or the A8 projection flip never "
           "reached this matrix";

    // (1) The A8 half: the mirrored image is the exact vertical mirror.
    u32 mirrorMismatches = 0;
    for (u32 y = 0; y < kSize; ++y)
        for (u32 x = 0; x < kSize; ++x)
            mirrorMismatches += (covered(kDirectNoCull, x, y) != covered(kMirrorNoCull, x, kSize - 1u - y)) ? 1u : 0u;
    EXPECT_EQ(mirrorMismatches, 0u)
        << "the mirrored image must be the exact vertical mirror of the direct one — " << mirrorMismatches
        << " of " << (kSize * kSize)
        << " pixels disagree, which is what a wrong Y-flip composition on the mirror camera looks like";

    // ...and the two are genuinely DIFFERENT images (a seam that dropped the
    // mirror matrix would render the caster twice in the same place, and a
    // self-mirror-symmetric result would satisfy (1) vacuously).
    u32 identicalRows = 0;
    for (u32 y = 0; y < kSize; ++y)
    {
        bool same = true;
        for (u32 x = 0; x < kSize && same; ++x)
            same = covered(kDirectNoCull, x, y) == covered(kMirrorNoCull, x, y);
        identicalRows += same ? 1u : 0u;
    }
    EXPECT_LT(identicalRows, kSize) << "every row identical => the mirror camera was never applied";

    // (2) The A1 half: culling ON must change NOTHING for either camera. The
    // caster is front-facing to the direct camera under the recorded CCW
    // winding, and front-facing to the mirror camera under the pass's
    // Clockwise override — the backend composes each with the seam's own flip.
    // Invert that composition and the quad becomes a back face and vanishes.
    const auto delta = [&](u32 a, u32 b)
    {
        u32 count = 0;
        for (u32 y = 0; y < kSize; ++y)
            for (u32 x = 0; x < kSize; ++x)
                count += (covered(a, x, y) != covered(b, x, y)) ? 1u : 0u;
        return count;
    };

    // The caster is authored counter-clockwise in world space, so it is front
    // facing to the DIRECT camera under the recorded CounterClockwise winding —
    // the engine's default and what every solid pass records. The reflection
    // reverses handedness, so the SAME caster is front facing to the MIRROR
    // camera only under PlanarReflectionRenderPass's Clockwise override. The
    // backend composes each with the seam's own front-face flip; invert that
    // composition and all four of these assertions swap.
    EXPECT_EQ(delta(kDirectCulledCCW, kDirectNoCull), 0u)
        << "back-face culling removed the DIRECT caster under the recorded CounterClockwise winding: the "
           "A1 front-face composition is inverted (observed CW coverage "
        << coveredCount(kDirectCulledCW) << ")";
    EXPECT_EQ(coveredCount(kDirectCulledCW), 0u)
        << "the DIRECT caster survived a Clockwise front winding — it must be a BACK face there";
    EXPECT_EQ(delta(kMirrorCulledCW, kMirrorNoCull), 0u)
        << "back-face culling removed the MIRRORED caster under PlanarReflectionRenderPass's Clockwise "
           "override (observed CCW coverage "
        << coveredCount(kMirrorCulledCCW) << ")";
    EXPECT_EQ(coveredCount(kMirrorCulledCCW), 0u)
        << "the MIRRORED caster survived a CounterClockwise front winding — the reflection's handedness "
           "reversal did not reach the rasterizer";
}

// =============================================================================
// Wave C item 13 — the GPU-OCCLUSION PAIR: two-phase indirect
// =============================================================================
//
// GPUDrivenOcclusionPass / DeferredGPUOcclusionPass share one shape: phase 1
// rasterizes the survivors, a TextureBarrier orders that framebuffer write
// against the following texture FETCH, a compute cull re-tests the rejects
// against the freshly-written depth and writes the phase-2 DrawElementsIndirect
// args, and phase 2 replays through those args. This tenant pins that shape on
// Vulkan end-to-end: RenderCommand::TextureBarrier, a GPU-authored args buffer,
// and DrawBoundElementsIndirect honouring an instanceCount the GPU decided.
//
// The production cull (assets/shaders/compute/InstanceOcclusionCull.comp) is
// NOT the compute stage here. It DOES compile on Vulkan now — its 15 bare
// default-block uniforms moved into the std140 InstanceCullParams block at
// binding 71 in this batch, and MigratedComputeShadersCompileOnVulkan
// asserts exactly that — so the original reason (SPIR-V cannot express a bare
// uniform) no longer applies. What still keeps it out is that driving it needs
// the instance-buffer plumbing this device-local fixture has no producer for.
// The stand-in below makes the SAME decision from the SAME input (phase 1's
// depth attachment, sampled after the barrier) and writes the SAME
// DrawElementsIndirectCommand POD, so what is under test — the backend
// entry points and the ordering — is the production path; only the cull's
// arithmetic is stubbed. Driving the real cull here is a Phase 8a follow-up.
//
// Two chains, differing ONLY in where phase 1's occluder sits, so the contract
// is a paired differential rather than an absolute:
//   * OCCLUDED: the occluder covers the probe -> the cull writes instanceCount
//     0 -> phase 2's indirect draw issues and paints NOTHING.
//   * VISIBLE:  the occluder sits on the other half -> instanceCount 1 -> the
//     same indirect draw paints the pattern.
// An indirect entry that ignored its args would paint in both (or neither).
TEST_F(VulkanPassSuite, GpuOcclusionPhaseTwoDrawsThroughGpuAuthoredIndirectArgs)
{
    constexpr u32 kSize = 64;
    constexpr u32 kProbeX = kSize / 4; // inside the LEFT half
    constexpr u32 kProbeY = kSize / 2;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    auto depthShader = Shader::Create("assets/shaders/DepthPrepass.glsl");
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(depthShader && blitShader);
    ASSERT_EQ(depthShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    const std::string cullSource = std::format(R"(#version 450 core
layout(local_size_x = 1) in;

// Phase 1's depth attachment, sampled AFTER RenderCommand::TextureBarrier().
layout(binding = 0) uniform sampler2D u_Phase1Depth;

// The phase-2 args. Field order is OloEngine::DrawElementsIndirectCommand ==
// VkDrawIndexedIndirectCommand, field for field (no translation on either
// backend).
layout(std430, binding = 17) buffer Phase2Args
{{
    uint IndexCount;
    uint InstanceCount;
    uint FirstIndex;
    uint BaseVertex;
    uint BaseInstance;
}} b_Args;

void main()
{{
    // "Did phase 1 already cover this probe?" — the reduced form of the
    // production reject test against the freshly built Hi-Z.
    float d = texelFetch(u_Phase1Depth, ivec2({}, {}), 0).r;
    b_Args.IndexCount = 3u;
    b_Args.InstanceCount = (d < 0.9) ? 0u : 1u;
    b_Args.FirstIndex = 0u;
    b_Args.BaseVertex = 0u;
    b_Args.BaseInstance = 0u;
}}
)",
                                               kProbeX, kProbeY);
    auto cullShader = ComputeShader::CreateFromSource("Phase2ArgsProbe", cullSource);
    ASSERT_TRUE(cullShader);

    ShaderBindingLayout::CameraUBO cameraData{};
    cameraData.ViewProjection = glm::mat4(1.0f);
    cameraData.View = glm::mat4(1.0f);
    cameraData.Projection = glm::mat4(1.0f);
    cameraData.PrevViewProjection = glm::mat4(1.0f);
    auto cameraUbo = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());

    const InstanceData identityInstance{};
    auto instanceSSBO = StorageBuffer::Create(sizeof(InstanceData), ShaderBindingLayout::SSBO_INSTANCE_DATA);
    instanceSSBO->SetData(&identityInstance, sizeof(identityInstance));
    instanceSSBO->Bind();

    // FullscreenBlit reads DRSParams@33 — an unbound UBO would collapse every
    // sample to texel (0,0) (the fixture contract in this file's header).
    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));
    auto redTexture = MakeSolidTexture(kSize, 255, 0, 0, 255);
    ASSERT_TRUE(redTexture);

    // The phase-1 occluders: one over the probe, one on the far side.
    auto occluderOverProbe = MakeV1Quad(-1.0f, 0.0f, -1.0f, 1.0f, 0.3f);
    auto occluderElsewhere = MakeV1Quad(0.0f, 1.0f, -1.0f, 1.0f, 0.3f);
    ASSERT_TRUE(occluderOverProbe && occluderElsewhere);

    struct Chain
    {
        Ref<VertexArray> Occluder;
        Ref<Framebuffer> Phase1;
        Ref<Framebuffer> Phase2;
        Ref<StorageBuffer> Args;
        u32 ExpectedInstances;
        const char* Name;
    };

    FramebufferSpecification phase1Spec;
    phase1Spec.Width = kSize;
    phase1Spec.Height = kSize;
    phase1Spec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::Depth };
    FramebufferSpecification phase2Spec;
    phase2Spec.Width = kSize;
    phase2Spec.Height = kSize;
    phase2Spec.Attachments = { FramebufferTextureFormat::RGBA8 };

    std::array<Chain, 2> chains{
        Chain{ occluderOverProbe, Framebuffer::Create(phase1Spec), Framebuffer::Create(phase2Spec),
               StorageBuffer::Create(5u * sizeof(u32), 17u), 0u, "occluded" },
        Chain{ occluderElsewhere, Framebuffer::Create(phase1Spec), Framebuffer::Create(phase2Spec),
               StorageBuffer::Create(5u * sizeof(u32), 17u), 1u, "visible" },
    };
    for (auto& chain : chains)
    {
        ASSERT_TRUE(chain.Phase1 && chain.Phase2 && chain.Args) << chain.Name;
        // Seed the args with a value NEITHER outcome can produce, so a cull
        // dispatch that silently never ran cannot be mistaken for either arm.
        const std::array<u32, 5> poison{ 3u, 7u, 0u, 0u, 0u };
        chain.Args->SetData(poison.data(), static_cast<u32>(poison.size() * sizeof(u32)));
    }

    for (auto& chain : chains)
    {
        SubmitFrame(
            [&]()
            {
                // --- phase 1: rasterize the occluder -------------------------
                chain.Phase1->Bind();
                RenderCommand::SetViewport(0, 0, kSize, kSize);
                RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
                RenderCommand::Clear();
                RenderCommand::SetBlendState(false);
                RenderCommand::DisableCulling();
                RenderCommand::SetDepthTest(true);
                RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
                RenderCommand::SetDepthMask(true);
                depthShader->Bind();
                chain.Occluder->Bind();
                RenderCommand::DrawIndexed(chain.Occluder, 6);
                chain.Phase1->Unbind();

                // The phase-1 draws just wrote this depth through the
                // fixed-function pipeline; the cull samples it as a texture.
                // This is GPUDrivenOcclusionPass's own call at its own place.
                RenderCommand::TextureBarrier();

                // --- the cull: phase 2's args, decided on the GPU ------------
                cullShader->Bind();
                RenderCommand::BindTexture(0, chain.Phase1->GetDepthAttachmentHandle());
                chain.Args->Bind();
                RenderCommand::DispatchCompute(1, 1, 1);
                // SSBO write -> indirect-args fetch.
                RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::Command);

                // The indirect replay ----------------------------
                chain.Phase2->Bind();
                RenderCommand::SetViewport(0, 0, kSize, kSize);
                RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
                RenderCommand::Clear();
                RenderCommand::SetDepthTest(false);
                RenderCommand::SetDepthMask(false);
                blitShader->Bind();
                RenderCommand::BindTexture(0, redTexture->GetRHIHandle());
                const auto triangle = MeshPrimitives::GetFullscreenTriangle();
                // DrawBoundElementsIndirect draws the RAW-bound vertex array
                // (the packet path's shape) — VertexArray::Bind() is a no-op on
                // this backend, so the handle must be published explicitly or
                // the draw finds no index buffer and drops.
                RenderCommand::BindVertexArrayRaw(triangle->GetRHIHandle());
                RenderCommand::DrawBoundElementsIndirect(chain.Args->GetRHIHandle(), RHI::PrimitiveTopology::TriangleList);
                RenderCommand::BindVertexArrayRaw(RHI::NullResource);
                chain.Phase2->Unbind();

                auto& vkApi = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
                RHI::Barrier toSampled{};
                toSampled.Resource = chain.Phase2->GetColorAttachmentHandle(0);
                toSampled.Before = RHI::Access::ColorAttachmentWrite;
                toSampled.After = RHI::Access::ShaderSampleRead;
                vkApi.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
            });

        EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u) << chain.Name << ": a draw dropped silently";

        std::array<u32, 5> args{};
        chain.Args->GetData(args.data(), static_cast<u32>(args.size() * sizeof(u32)));
        EXPECT_EQ(args[0], 3u) << chain.Name << ": the cull must have written the index count";
        EXPECT_EQ(args[1], chain.ExpectedInstances)
            << chain.Name << ": the cull's instanceCount decision (7 here means the dispatch never ran)";

        TArray64<u8> rendered;
        auto* vkPhase2 = static_cast<VulkanFramebuffer*>(chain.Phase2.Raw());
        ASSERT_TRUE(vkPhase2->GetColorAttachmentImage(0) &&
                    vkPhase2->GetColorAttachmentImage(0)->GetData(rendered, 0))
            << chain.Name << ": phase-2 readback failed";
        ASSERT_EQ(rendered.Num(), static_cast<sizet>(kSize) * kSize * 4u);
        const sizet centre = (static_cast<sizet>(kSize / 2) * kSize + kSize / 2) * 4u;
        if (chain.ExpectedInstances == 0u)
        {
            EXPECT_LT(rendered[centre + 0], 8u)
                << "instanceCount 0 must draw NOTHING — an indirect entry that ignored its args paints here";
        }
        else
        {
            EXPECT_GT(rendered[centre + 0], 200u)
                << "instanceCount 1 must draw the pattern — the indirect entry never issued";
        }
    }

    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore)
        << "TextureBarrier / DrawBoundElementsIndirect must no longer be unimplemented stubs";
}

// =============================================================================
// DDGI: the direction-addressed capture's row convention
// =============================================================================
//
// RHIProjectionSeam.h carried a KNOWN LIMIT from batch 1: a cubemap FACE BAKE
// is addressed by DIRECTION, not by uv, so the seam's clip-y negation stores
// every face ROW-MIRRORED relative to the GL bake while direction->texel
// addressing stays API-identical — the relight then reads the wrong row of the
// right face. DDGIProbeUpdatePass::CaptureProbe is the engine's live instance
// of that shape (six 90-degree faces into one atlas tile each).
//
// The fix is at the PROJECTION, not at the readback and not at the face basis:
// RHI::AdjustCaptureProjectionForBackend applies the seam's z remap WITHOUT its
// y flip, so the stored rows stay byte-identical to the GL bake while depth
// keeps its GL-shaped contents. (Negating the face's UP vector — the first
// thing one reaches for — does NOT work: lookAt derives right =
// cross(forward, up), so it rolls the face 180 degrees instead of mirroring it.
// This tenant caught that, which is why the note is here.)
//
// The tenant renders one face of the capture recipe twice: once through the
// production path and once through the SCREEN seam the capture must not use.
// The contract has two halves, and both are needed:
//   * the two are exact vertical MIRRORS — i.e. the bug is real and, without
//     this pin, would have been silent;
//   * the capture path puts a caster displaced along the face's -up direction
//     in the SECOND half of memory, which is where GL's bake puts it (memory
//     row 0 is clip y = -w on BOTH backends, and the face basis maps world +y
//     to POSITIVE view y here, so ndc_y > 0).
//
// The full pass body is out of reach here for the batch-3 reason: CaptureProbe
// drives Renderer3D/HeapBinding statics and a caster registry that are
// GL-currency mid-suite with no setter. What is under test is the seam
// decision the port turns on, driven through the pass's own lookAt recipe.
TEST_F(VulkanPassSuite, DdgiCaptureFaceBasisCancelsTheSeamRowMirror)
{
    constexpr u32 kSize = 64;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());

    auto depthShader = Shader::Create("assets/shaders/ShadowDepth.glsl");
    ASSERT_TRUE(depthShader);
    ASSERT_EQ(depthShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    // DDGIProbeUpdatePass's face 0 (+X) basis, verbatim.
    const glm::vec3 probe{ 0.0f, 0.0f, 0.0f };
    const glm::vec3 faceTarget{ 1.0f, 0.0f, 0.0f };
    const glm::vec3 faceUp{ 0.0f, -1.0f, 0.0f };
    const glm::mat4 projection = glm::perspective(glm::radians(90.0f), 1.0f, 0.05f, 50.0f);

    const InstanceData identityInstance{};
    auto instanceSSBO = StorageBuffer::Create(sizeof(InstanceData), ShaderBindingLayout::SSBO_INSTANCE_DATA);
    instanceSSBO->SetData(&identityInstance, sizeof(identityInstance));
    instanceSSBO->Bind();

    auto cameraUbo = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    const auto uploadFace = [&](bool captureSeam)
    {
        const glm::mat4 view = glm::lookAt(probe, probe + faceTarget, faceUp);
        const glm::mat4 vp = projection * view;
        ShaderBindingLayout::CameraUBO cameraData{};
        cameraData.ViewProjection = captureSeam ? RHI::AdjustCaptureProjectionForBackend(vp)
                                                : RHI::AdjustProjectionForBackend(vp);
        cameraData.View = view;
        cameraData.Projection = captureSeam ? RHI::AdjustCaptureProjectionForBackend(projection)
                                            : RHI::AdjustProjectionForBackend(projection);
        cameraData.PrevViewProjection = cameraData.ViewProjection;
        cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());
    };

    // A caster in front of the probe (+x), displaced toward world +y — i.e.
    // along -faceUp. Asymmetric in BOTH axes so a row mirror is unmistakable.
    // MakeV1Quad authors the xy plane, so build the +x-facing quad directly.
    struct EngineVertex
    {
        glm::vec3 Position;
        glm::vec3 Normal;
        glm::vec2 TexCoord;
    };
    const std::array<EngineVertex, 4> casterVertices{
        EngineVertex{ { 2.0f, 0.4f, -0.9f }, { -1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f } },
        EngineVertex{ { 2.0f, 0.4f, -0.2f }, { -1.0f, 0.0f, 0.0f }, { 1.0f, 0.0f } },
        EngineVertex{ { 2.0f, 1.2f, -0.2f }, { -1.0f, 0.0f, 0.0f }, { 1.0f, 1.0f } },
        EngineVertex{ { 2.0f, 1.2f, -0.9f }, { -1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f } },
    };
    u32 casterIndices[] = { 0u, 1u, 2u, 2u, 3u, 0u };
    auto caster = VertexArray::Create();
    auto casterVb = VertexBuffer::Create(const_cast<f32*>(reinterpret_cast<const f32*>(casterVertices.data())),
                                         static_cast<u32>(sizeof(casterVertices)));
    casterVb->SetLayout({ { ShaderDataType::Float3, "a_Position" },
                          { ShaderDataType::Float3, "a_Normal" },
                          { ShaderDataType::Float2, "a_TexCoord" } });
    caster->AddVertexBuffer(casterVb);
    caster->SetIndexBuffer(IndexBuffer::Create(casterIndices, 6));

    constexpr u32 kCaptureSeam = 0; // production Vulkan capture path
    constexpr u32 kScreenSeam = 1;  // what the screen seam would store

    Texture2DArraySpecification arraySpec;
    arraySpec.Width = kSize;
    arraySpec.Height = kSize;
    arraySpec.Layers = 2;
    arraySpec.Format = Texture2DArrayFormat::DEPTH_COMPONENT32F;
    auto faces = Texture2DArray::Create(arraySpec);
    ASSERT_TRUE(faces);

    FramebufferSpecification depthSpec;
    depthSpec.Width = kSize;
    depthSpec.Height = kSize;
    depthSpec.Attachments = { FramebufferTextureFormat::ShadowDepth };
    Ref<Framebuffer> faceFramebuffer = Framebuffer::Create(depthSpec);
    ASSERT_TRUE(faceFramebuffer);

    SubmitFrame(
        [&]()
        {
            faceFramebuffer->Bind();
            RenderCommand::SetViewport(0, 0, kSize, kSize);
            RenderCommand::SetBlendState(false);
            // The capture must SEE backfaces (in-wall probe classification), so
            // the production loop disables culling — copied here so the face
            // basis, not the winding, decides the result.
            RenderCommand::DisableCulling();
            RenderCommand::SetDepthTest(true);
            RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
            RenderCommand::SetDepthMask(true);
            depthShader->Bind();

            const auto renderFace = [&](u32 layer, bool captureSeam)
            {
                uploadFace(captureSeam);
                faceFramebuffer->AttachDepthTextureArrayLayer(faces->GetRHIHandle(), layer);
                RenderCommand::ClearDepthOnly();
                caster->Bind();
                RenderCommand::DrawIndexed(caster, 6);
            };

            renderFace(kCaptureSeam, true);
            renderFace(kScreenSeam, false);

            std::array<RHI::Barrier, 2> toSampled{};
            for (u32 layer = 0; layer < 2u; ++layer)
            {
                toSampled[layer].Resource = faces->GetRHIHandle();
                toSampled[layer].Range.BaseMip = 0u;
                toSampled[layer].Range.MipCount = 1u;
                toSampled[layer].Range.BaseLayer = layer;
                toSampled[layer].Range.LayerCount = 1u;
                toSampled[layer].Before = RHI::Access::DepthStencilAttachmentWrite;
                toSampled[layer].After = RHI::Access::ShaderSampleRead;
            }
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span<const RHI::Barrier>{ toSampled });
        });

    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 2u);
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);

    std::array<std::vector<f32>, 2> stored;
    for (u32 layer = 0; layer < 2u; ++layer)
    {
        ASSERT_TRUE(ReadDepthArrayLayer(faces, layer, stored[layer])) << "face layer " << layer << " readback failed";
        ASSERT_EQ(stored[layer].size(), static_cast<sizet>(kSize) * kSize);
    }
    const auto covered = [&](u32 layer, u32 x, u32 y)
    { return stored[layer][static_cast<sizet>(y) * kSize + x] < 0.999f; };

    u32 compensatedPixels = 0;
    u32 minRow = kSize;
    u32 maxRow = 0;
    u32 mirrorMismatches = 0;
    for (u32 y = 0; y < kSize; ++y)
    {
        for (u32 x = 0; x < kSize; ++x)
        {
            if (covered(kCaptureSeam, x, y))
            {
                ++compensatedPixels;
                minRow = std::min(minRow, y);
                maxRow = std::max(maxRow, y);
            }
            mirrorMismatches += (covered(kCaptureSeam, x, y) != covered(kScreenSeam, x, kSize - 1u - y)) ? 1u : 0u;
        }
    }

    EXPECT_GT(compensatedPixels, 50u) << "the capture face rasterized nothing";
    EXPECT_EQ(mirrorMismatches, 0u)
        << "the capture-seam and screen-seam faces must be exact vertical mirrors — that difference IS the "
           "row-mirroring the screen seam would otherwise bake into every direction-addressed capture";

    // Memory row 0 is clip y = -w on BOTH backends, so a capture whose
    // projection carries no y flip stores exactly what GL stores. Face 0's
    // basis is up = (0,-1,0) — lookAt's camera-up IS that vector — so the
    // caster at world +y sits at NEGATIVE view y, hence ndc_y < 0, hence the
    // FIRST half of memory, the same half GL's bake writes.
    EXPECT_LT(maxRow, kSize / 2u)
        << "the caster must land in the first half of the stored face (rows " << minRow << ".." << maxRow
        << ") — the second half means the screen seam's clip-y negation reached the capture projection";
}

// =============================================================================
// DDGI: the capture's FACING convention
// =============================================================================
//
// The row-mirror tenant above settles WHERE a capture stores a caster. This one
// settles WHICH SIDE of it the capture thinks it sees. DDGI_Capture.glsl writes
// gl_FrontFacing into RT0.a (1.0 front, 0.5 back), DDGI_Relocate.comp calls a
// probe whose hits are more than a quarter backfaces in-wall (Inactive), and an
// Inactive probe is never relit. The capture projection drops the seam's y flip,
// which drops half of the facing composition: under the engine's CCW default
// every Vulkan front face read as a backface, every probe of every volume went
// Inactive, the irradiance atlas stayed zero and the lit passes fell back to
// ambient. Live, a horse lit by a 32-probe volume moved by 0.02-0.4 luma on
// Vulkan against 1-2.6 on GL, with no error and no VUID.
//
// The fix is the winding RHI::CaptureFrontFaceForBackend returns, set by
// DDGIProbeUpdatePass::ApplyCaptureRasterState — which this tenant calls, so it
// pins the production state rather than a copy. Two casters through the real
// DDGI_Capture.glsl, one wound to face the probe (GL-front: its right-hand
// normal points at the eye) and one wound away, told apart by base colour:
//   * production state: the facing one is tagged front, the other back;
//   * the pre-fix state (the engine's raw CCW default) inverts both tags. That
//     is the negative control — it proves the tenant can still see the bug.
TEST_F(VulkanPassSuite, DdgiCaptureFrontFacingMatchesGlUnderTheCaptureSeam)
{
    constexpr u32 kSize = 64;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());

    auto captureShader = Shader::Create("assets/shaders/DDGI_Capture.glsl");
    ASSERT_TRUE(captureShader);
    ASSERT_EQ(captureShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    auto whiteAlbedo = MakeSolidTexture(4, 255, 255, 255, 255);
    ASSERT_NE(whiteAlbedo, nullptr);
    // Probe data: offset 0, so the vertex stage's eye sits at the lattice point.
    auto probeData = MakeSolidTexture(4, 0, 0, 0, 0);
    ASSERT_NE(probeData, nullptr);

    // One cascade of one probe at the origin, spacing 1 — the minimum the
    // vertex stage's index -> tile -> position helpers need to resolve probe 0.
    UBOStructures::DDGIVolumeUBO volume{};
    volume.GridDimensions = glm::ivec4(1, 1, 1, 1);
    volume.ProbeSpacing = glm::vec4(1.0f, 1.0f, 1.0f, 1.0f);
    volume.CascadeCount = 1;
    volume.CascadeSpacing[0] = glm::vec4(1.0f, 1.0f, 1.0f, 1.0f);
    auto volumeUbo = UniformBuffer::Create(UBOStructures::DDGIVolumeUBO::GetSize(), ShaderBindingLayout::UBO_DDGI);
    volumeUbo->SetData(&volume, UBOStructures::DDGIVolumeUBO::GetSize());

    // DDGIProbeUpdatePass's face 0 (+X) basis and projection, verbatim.
    const glm::mat4 projection = glm::perspective(glm::radians(90.0f), 1.0f, 0.05f, 50.0f);
    const glm::mat4 view = glm::lookAt(glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f));
    ShaderBindingLayout::CameraUBO cameraData{};
    cameraData.ViewProjection = RHI::AdjustCaptureProjectionForBackend(projection * view);
    cameraData.View = view;
    cameraData.Projection = RHI::AdjustCaptureProjectionForBackend(projection);
    cameraData.PrevViewProjection = cameraData.ViewProjection;
    auto cameraUbo = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());
    auto passDataUbo =
        UniformBuffer::Create(UBOStructures::DDGIPassDataUBO::GetSize(), ShaderBindingLayout::UBO_USER_0);

    // Two quads in the x = 2 plane, either side of z = 0. The engine Vertex
    // stream (32 B) the capture's V1 pull reads.
    struct EngineVertex
    {
        glm::vec3 Position;
        glm::vec3 Normal;
        glm::vec2 TexCoord;
    };
    const auto makeQuad = [](f32 zMin, f32 zMax, bool facesProbe)
    {
        const std::array<EngineVertex, 4> vertices{
            EngineVertex{ { 2.0f, 0.2f, zMin }, { -1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f } },
            EngineVertex{ { 2.0f, 0.2f, zMax }, { -1.0f, 0.0f, 0.0f }, { 1.0f, 0.0f } },
            EngineVertex{ { 2.0f, 0.9f, zMax }, { -1.0f, 0.0f, 0.0f }, { 1.0f, 1.0f } },
            EngineVertex{ { 2.0f, 0.9f, zMin }, { -1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f } },
        };
        // (v1 - v0) x (v2 - v0) = (0,0,dz) x (0,dy,dz) = (-dy*dz, 0, 0): the
        // 0-1-2 order's right-hand normal points at the probe (-x), which is
        // front-facing under GL's CCW. The reversed order faces away.
        u32 facing[] = { 0u, 1u, 2u, 2u, 3u, 0u };
        u32 away[] = { 0u, 2u, 1u, 0u, 3u, 2u };
        auto va = VertexArray::Create();
        auto vb = VertexBuffer::Create(const_cast<f32*>(reinterpret_cast<const f32*>(vertices.data())),
                                       static_cast<u32>(sizeof(vertices)));
        vb->SetLayout({ { ShaderDataType::Float3, "a_Position" },
                        { ShaderDataType::Float3, "a_Normal" },
                        { ShaderDataType::Float2, "a_TexCoord" } });
        va->AddVertexBuffer(vb);
        va->SetIndexBuffer(IndexBuffer::Create(facesProbe ? facing : away, 6));
        return va;
    };
    auto facingQuad = makeQuad(-0.9f, -0.2f, true); // drawn red
    auto awayQuad = makeQuad(0.2f, 0.9f, false);    // drawn green

    // The production capture target's attachment shape.
    FramebufferSpecification spec;
    spec.Width = kSize;
    spec.Height = kSize;
    spec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::RGBA16F,
                         FramebufferTextureFormat::ShadowDepth };
    Ref<Framebuffer> target = Framebuffer::Create(spec);
    ASSERT_TRUE(target);

    struct FacingCounts
    {
        u32 FacingTaggedFront = 0;
        u32 FacingTaggedBack = 0;
        u32 AwayTaggedFront = 0;
        u32 AwayTaggedBack = 0;
        u32 Unclassified = 0;
    };

    const auto capture = [&](bool productionWinding) -> FacingCounts
    {
        FacingCounts counts;
        SubmitFrame(
            [&]()
            {
                target->Bind();
                RenderCommand::SetViewport(0, 0, kSize, kSize);
                target->ClearAttachment(0, glm::vec4(0.0f));
                target->ClearAttachment(1, glm::vec4(0.0f, 0.0f, -1.0f, 0.0f));
                RenderCommand::ClearDepthOnly();

                DDGIProbeUpdatePass::ApplyCaptureRasterState();
                if (!productionWinding)
                {
                    RenderCommand::SetFrontFace(RHI::FrontFace::CounterClockwise); // the pre-fix state
                }

                captureShader->Bind();
                cameraUbo->Bind();
                volumeUbo->Bind();
                passDataUbo->Bind();
                RenderCommand::BindTexture(0, whiteAlbedo->GetRHIHandle());
                RenderCommand::BindTexture(1, probeData->GetRHIHandle());

                const auto drawCaster = [&](const Ref<VertexArray>& va, const glm::vec4& baseColor)
                {
                    UBOStructures::DDGIPassDataUBO data{};
                    data.Model = glm::mat4(1.0f);
                    data.NormalMatrix = glm::mat4(1.0f);
                    data.BaseColor = baseColor;
                    data.ProbePosition = glm::vec4(0.0f);
                    passDataUbo->SetData(&data, sizeof(data));
                    va->Bind();
                    RenderCommand::DrawIndexed(va, 6);
                };
                drawCaster(facingQuad, glm::vec4(1.0f, 0.0f, 0.0f, 1.0f));
                drawCaster(awayQuad, glm::vec4(0.0f, 1.0f, 0.0f, 1.0f));

                DDGIProbeUpdatePass::RestoreCaptureRasterState();

                RHI::Barrier toSampled{};
                toSampled.Resource = target->GetColorAttachmentHandle(0);
                toSampled.Before = RHI::Access::ColorAttachmentWrite;
                toSampled.After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
            });

        EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 2u) << "both casters must draw";
        EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);

        TArray64<u8> pixels;
        auto* vkTarget = static_cast<VulkanFramebuffer*>(target.Raw());
        if (vkTarget->GetColorAttachmentImage(0) == nullptr || !vkTarget->GetColorAttachmentImage(0)->GetData(pixels, 0) ||
            pixels.Num() != static_cast<sizet>(kSize) * kSize * 4)
        {
            ADD_FAILURE() << "capture RT0 readback failed";
            return counts;
        }
        for (sizet i = 0; i < pixels.Num(); i += 4)
        {
            const bool red = pixels[i + 0] > 200 && pixels[i + 1] < 50;
            const bool green = pixels[i + 1] > 200 && pixels[i + 0] < 50;
            if (!red && !green)
            {
                continue; // the 0-alpha clear
            }
            const int alpha = static_cast<int>(pixels[i + 3]);
            const bool front = alpha >= 250;                // DDGI_HIT_FRONTFACE = 1.0
            const bool back = alpha >= 120 && alpha <= 136; // DDGI_HIT_BACKFACE = 0.5
            if (!front && !back)
            {
                ++counts.Unclassified;
            }
            else if (red)
            {
                ++(front ? counts.FacingTaggedFront : counts.FacingTaggedBack);
            }
            else
            {
                ++(front ? counts.AwayTaggedFront : counts.AwayTaggedBack);
            }
        }
        return counts;
    };

    const FacingCounts production = capture(true);
    EXPECT_GT(production.FacingTaggedFront, 50u) << "the caster facing the probe rasterized nothing tagged front";
    EXPECT_EQ(production.FacingTaggedBack, 0u)
        << "a caster facing the probe was tagged BACKFACE — the capture winding is not compensating the capture "
           "seam (RHI::CaptureFrontFaceForBackend), and every probe it sees will classify as in-wall";
    EXPECT_GT(production.AwayTaggedBack, 50u) << "the caster facing away rasterized nothing tagged back";
    EXPECT_EQ(production.AwayTaggedFront, 0u) << "a caster facing AWAY from the probe was tagged front";
    EXPECT_EQ(production.Unclassified, 0u) << "RT0.a must hold exactly the 1.0 / 0.5 facing tags";

    // Negative control: the engine's raw CCW default, i.e. the pre-fix state.
    // On Vulkan it must invert both tags — if it does not, this tenant has lost
    // the ability to see the bug it pins.
    const FacingCounts preFix = capture(false);
    EXPECT_GT(preFix.FacingTaggedBack, 50u)
        << "negative control: without the capture winding a GL-front caster must read back-facing on Vulkan";
    EXPECT_EQ(preFix.FacingTaggedFront, 0u);
    EXPECT_GT(preFix.AwayTaggedFront, 50u);
    EXPECT_EQ(preFix.AwayTaggedBack, 0u);
}

// =============================================================================
// WATER: the tessellated pipeline shape (A10)
// =============================================================================
//
// Water.glsl is the engine's only four-stage program (vertex -> TCS -> TES ->
// fragment), so it is the first shader to need a pipeline shape the backend did
// not have: VkPipelineTessellationStateCreateInfo, PATCH_LIST topology, and the
// patch size as a PSO axis (patchControlPoints is dynamic only under
// extendedDynamicState2PatchControlPoints, which is NOT on the ADR 0010 floor,
// so SetPatchVertexCount joins VulkanPipelineBuilder::Key). This tenant is the
// floor the survey named: the tessellated pipeline BUILDS and a patch draw
// RECORDS AND RASTERIZES. A full water-surface contract (Gerstner displacement,
// refraction, foam, SSR) is disproportionate here — the water fragment stage
// samples 11 textures and reads the scene's own colour/depth, and its physical
// contract is already pinned on GL by WaterRenderingTest /
// WaterVisualEvidenceTest.
//
// The draw goes through RenderCommand::DrawIndexedPatches — the facade entry
// DrawTerrainPatch/DrawWater decode to — so the recorded patch size, the
// PATCH_LIST topology and the TCS/TES stages all have to line up or the draw
// drops (counted) instead of silently rendering as triangles.
TEST_F(VulkanPassSuite, WaterTessellatedPipelineBuildsAndRasterizesAPatchDraw)
{
    constexpr u32 kSize = 64;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    auto waterShader = Shader::Create("assets/shaders/Water.glsl");
    ASSERT_TRUE(waterShader);
    ASSERT_EQ(waterShader->GetCompilationStatus(), ShaderCompilationStatus::Ready)
        << "Water.glsl must compile all FOUR stages through shaderc (V1 pull branch in the vertex stage; "
           "the tessellation stages consume varyings and need none)";

    // --- every binding the four stages declare that decides geometry ---------
    // Identity camera + identity model: the patch is authored in clip space, so
    // "did it rasterize" is a plain coverage question. The samplers the
    // fragment stage declares (normal maps, scene depth/colour, foam, planar
    // reflection, environment) are deliberately left to the typed NULL
    // descriptors — they tint the surface, they do not decide whether it
    // rasterizes.
    ShaderBindingLayout::CameraUBO cameraData{};
    cameraData.ViewProjection = glm::mat4(1.0f);
    cameraData.View = glm::mat4(1.0f);
    cameraData.Projection = glm::mat4(1.0f);
    cameraData.PrevViewProjection = glm::mat4(1.0f);
    auto cameraUbo = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());

    const InstanceData identityInstance{};
    auto instanceSSBO = StorageBuffer::Create(sizeof(InstanceData), ShaderBindingLayout::SSBO_INSTANCE_DATA);
    instanceSSBO->SetData(&identityInstance, sizeof(identityInstance));
    instanceSSBO->Bind();

    ShaderBindingLayout::WaterUBO water{};
    water.WaveParams = { 0.0f, 1.0f, 0.0f, 1.0f }; // time 0, no amplitude — a FLAT patch
    water.WaveDir0 = { 1.0f, 0.0f, 0.0f, 10.0f };
    water.WaveDir1 = { 0.0f, 1.0f, 0.0f, 10.0f };
    water.WaterColor = { 0.0f, 0.4f, 0.8f, 1.0f };     // opaque so the coverage test is unambiguous
    water.WaterDeepColor = { 0.0f, 0.1f, 0.3f, 0.0f }; // reflectivity 0 — no env/planar contribution
    water.VisualParams = { 5.0f, 0.0f, 1.0f, 0.0f };
    water.NormalMapScroll = { 0.0f, 0.0f, 0.0f, 0.0f };
    water.NormalMapSpeed = { 0.0f, 0.0f, 0.0f, 0.0f };
    water.LightDirection = { 0.0f, -1.0f, 0.0f, 0.0f };
    water.ScreenParams = { static_cast<f32>(kSize), static_cast<f32>(kSize), 1.0f / kSize, 1.0f / kSize };
    water.DepthRefractionParams = { 1.0f, 0.0f, 0.0f, 0.0f };
    water.RefractionColor = { 1.0f, 1.0f, 1.0f, 0.0f };
    water.FoamParams = { 10.0f, 1.0f, 1.0f, 0.0f };
    water.FoamParams2 = { 1.0f, 1.0f, 0.0f, 0.0f };
    water.SSSColor = { 0.0f, 0.0f, 0.0f, 0.0f };
    water.SSRParams = { 0.0f, 0.0f, 0.0f, 0.0f }; // SSR off
    // THE knob under test: tessellation ACTIVE, frustum cull off (the patch is
    // already in clip space, so the TCS's distance-based cull has no camera to
    // reason about).
    water.TessParams = { 4.0f, 1.0f, 100.0f, 0.0f };
    water.FFTParams = { 0.0f, 1.0f, 1.0f, 1.0f }; // Gerstner, not FFT
    auto waterUbo = UniformBuffer::Create(ShaderBindingLayout::WaterUBO::GetSize(), ShaderBindingLayout::UBO_WATER);
    waterUbo->SetData(&water, ShaderBindingLayout::WaterUBO::GetSize());

    // PlanarReflectionParams (43): disabled. Left unbound this would read the
    // null address — deterministic zeros, which happens to mean "disabled" too,
    // but the fixture contract is to bind every declared block.
    struct PlanarReflectionParamsBlock
    {
        glm::mat4 ViewProjection{ 1.0f };
        glm::vec4 Params{ 0.0f };
    } planarParams;
    auto planarUbo = UniformBuffer::Create(static_cast<u32>(sizeof(planarParams)), 43u);
    planarUbo->SetData(&planarParams, static_cast<u32>(sizeof(planarParams)));

    // The water fragment stage writes o_Color@0, o_EntityID@1, o_ViewNormal@2,
    // o_Velocity@3 — the scene framebuffer's shape. An attachment short of that
    // is a validation warning about an output with no attachment.
    FramebufferSpecification sceneSpec;
    sceneSpec.Width = kSize;
    sceneSpec.Height = kSize;
    sceneSpec.Attachments = { FramebufferTextureFormat::RGBA16F, FramebufferTextureFormat::RED_INTEGER,
                              FramebufferTextureFormat::RG16F, FramebufferTextureFormat::RG16F,
                              FramebufferTextureFormat::Depth };
    Ref<Framebuffer> sceneFramebuffer = Framebuffer::Create(sceneSpec);
    ASSERT_TRUE(sceneFramebuffer);

    // Coverage is read off DEPTH, not colour. The water fragment stage's colour
    // is a function of eleven samplers this tenant deliberately leaves at the
    // typed NULL descriptors (scene depth/colour, normal maps, foam, planar
    // reflection, environment) plus a full lighting/refraction/foam evaluation
    // — it can legitimately resolve to black, and "the pipeline built and the
    // patch rasterized" must not hinge on that arithmetic. Depth is written by
    // the fixed-function pipeline for every fragment the patch produces (the
    // stage's only `discard` is the render-from-below waterline branch, which
    // u_NormalMapSpeed.w = 0 keeps inert), so it is the honest witness. It
    // rides the item-11 layered path, whose readback helper this reuses.
    Texture2DArraySpecification depthArraySpec;
    depthArraySpec.Width = kSize;
    depthArraySpec.Height = kSize;
    depthArraySpec.Layers = 1;
    depthArraySpec.Format = Texture2DArrayFormat::DEPTH_COMPONENT32F;
    auto patchDepth = Texture2DArray::Create(depthArraySpec);
    ASSERT_TRUE(patchDepth);

    // One triangular PATCH covering the lower-left half of the target. The
    // engine `Vertex` layout (V1) is what the water VAO carries in production.
    struct EngineVertex
    {
        glm::vec3 Position;
        glm::vec3 Normal;
        glm::vec2 TexCoord;
    };
    const std::array<EngineVertex, 3> patchVertices{
        EngineVertex{ { -0.9f, -0.9f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f } },
        EngineVertex{ { 0.9f, -0.9f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f } },
        EngineVertex{ { -0.9f, 0.9f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 1.0f } },
    };
    u32 patchIndices[] = { 0u, 1u, 2u };
    auto patchVao = VertexArray::Create();
    auto patchVb = VertexBuffer::Create(const_cast<f32*>(reinterpret_cast<const f32*>(patchVertices.data())),
                                        static_cast<u32>(sizeof(patchVertices)));
    patchVb->SetLayout({ { ShaderDataType::Float3, "a_Position" },
                         { ShaderDataType::Float3, "a_Normal" },
                         { ShaderDataType::Float2, "a_TexCoord" } });
    patchVao->AddVertexBuffer(patchVb);
    patchVao->SetIndexBuffer(IndexBuffer::Create(patchIndices, 3));

    SubmitFrame(
        [&]()
        {
            sceneFramebuffer->Bind();
            sceneFramebuffer->AttachDepthTextureArrayLayer(patchDepth->GetRHIHandle(), 0u);
            RenderCommand::SetViewport(0, 0, kSize, kSize);
            RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
            RenderCommand::Clear();
            RenderCommand::SetBlendState(false);
            // A tessellated patch's winding after subdivision is the TES's
            // business (`layout(..., ccw)` there); culling off keeps this
            // tenant about the pipeline shape, not about winding.
            RenderCommand::DisableCulling();
            RenderCommand::SetDepthTest(true);
            RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
            RenderCommand::SetDepthMask(true);

            waterShader->Bind();
            patchVao->Bind();
            // 3 control points per patch — WaterRenderPass's own value, and the
            // TCS's `layout(vertices = 3) out`.
            RenderCommand::DrawIndexedPatches(patchVao, 3u, 3u);
            sceneFramebuffer->Unbind();

            RHI::Barrier toSampled{};
            toSampled.Resource = patchDepth->GetRHIHandle();
            toSampled.Range.BaseMip = 0u;
            toSampled.Range.MipCount = 1u;
            toSampled.Range.BaseLayer = 0u;
            toSampled.Range.LayerCount = 1u;
            toSampled.Before = RHI::Access::DepthStencilAttachmentWrite;
            toSampled.After = RHI::Access::ShaderSampleRead;
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
        });

    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 1u)
        << "the patch draw must reach the recorder — a tessellation pipeline that failed to build drops it";
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore)
        << "DrawIndexedPatches must no longer be an unimplemented stub";

    std::vector<f32> depth;
    ASSERT_TRUE(ReadDepthArrayLayer(patchDepth, 0u, depth)) << "patch depth readback failed";
    ASSERT_EQ(depth.size(), static_cast<sizet>(kSize) * kSize);
    const auto covered = [&](u32 x, u32 y)
    { return depth[static_cast<sizet>(y) * kSize + x] < 0.999f; };

    // The patch is the lower-left half of clip space (hypotenuse x + y = 0) and
    // the camera matrices are raw identity here, so ndc == the authored
    // position and buffer row r samples ndc_y = 2r/kSize - 1:
    //   (8, 40)  -> ndc (-0.75,  0.25): inside
    //   (56, 56) -> ndc ( 0.75,  0.75): outside
    EXPECT_TRUE(covered(8u, 40u))
        << "the tessellated patch rasterized NOTHING — a PATCH_LIST draw against a pipeline carrying no "
           "tessellation state produces no primitives at all";
    EXPECT_FALSE(covered(56u, 56u))
        << "outside the patch must stay at the clear depth — a patch that rasterized as a full-screen "
           "primitive would fail here";

    u32 coveredTexels = 0;
    for (u32 y = 0; y < kSize; ++y)
        for (u32 x = 0; x < kSize; ++x)
            coveredTexels += covered(x, y) ? 1u : 0u;
    // Half of a 64x64 target is 2048; the authored triangle spans 0.9 of each
    // axis, so ~1650. Bounded loosely on both sides: the point is that the
    // subdivided patch covers its triangle and not the whole target.
    EXPECT_GT(coveredTexels, 1000u) << "the patch covered " << coveredTexels << " texels";
    EXPECT_LT(coveredTexels, 2600u) << "the patch covered " << coveredTexels << " texels";

    // --- Phase 2: the SAME patch with back-face culling ON (#691, the
    // water-murk regression). The TES declares `ccw` against GL's LOWER_LEFT
    // tessellation domain; Vulkan's default UPPER_LEFT origin mirrors the
    // generated v coordinate, which flips every emitted triangle's winding —
    // this exact draw back-culled to nothing while the editor's sea shaded its
    // BACK face into a grey murk (normal down, fresnel collapsed, deep-colour
    // blend pinned) with every binding, UBO and mirror input verified correct.
    // Pinned by VK_TESSELLATION_DOMAIN_ORIGIN_LOWER_LEFT on every patch
    // pipeline: culled coverage here means the domain origin regressed.
    SubmitFrame(
        [&]()
        {
            sceneFramebuffer->Bind();
            sceneFramebuffer->AttachDepthTextureArrayLayer(patchDepth->GetRHIHandle(), 0u);
            RenderCommand::SetViewport(0, 0, kSize, kSize);
            RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
            RenderCommand::Clear();
            RenderCommand::SetBlendState(false);
            RenderCommand::BackCull();
            RenderCommand::SetFrontFace(RHI::FrontFace::CounterClockwise);
            RenderCommand::SetDepthTest(true);
            RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
            RenderCommand::SetDepthMask(true);

            waterShader->Bind();
            patchVao->Bind();
            RenderCommand::DrawIndexedPatches(patchVao, 3u, 3u);
            RenderCommand::DisableCulling();
            sceneFramebuffer->Unbind();

            RHI::Barrier toSampled{};
            toSampled.Resource = patchDepth->GetRHIHandle();
            toSampled.Range.BaseMip = 0u;
            toSampled.Range.MipCount = 1u;
            toSampled.Range.BaseLayer = 0u;
            toSampled.Range.LayerCount = 1u;
            toSampled.Before = RHI::Access::DepthStencilAttachmentWrite;
            toSampled.After = RHI::Access::ShaderSampleRead;
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
        });

    std::vector<f32> culledDepth;
    ASSERT_TRUE(ReadDepthArrayLayer(patchDepth, 0u, culledDepth)) << "phase-2 depth readback failed";
    ASSERT_EQ(culledDepth.size(), static_cast<sizet>(kSize) * kSize);
    EXPECT_LT(culledDepth[static_cast<sizet>(40) * kSize + 8], 0.999f)
        << "the ccw tessellated patch was BACK-CULLED — the pipeline's tessellation domain origin is not "
           "GL's LOWER_LEFT, so the tessellator mirrored the generated winding";
}

// =============================================================================
// Terrain VT feedback absence (issue #1390).
//
// With the virtual texture off nothing publishes SSBO_TERRAIN_VT, so a terrain
// draw substitutes the null block for TerrainVTFeedback. The shader writes it
// only behind `vtParams.Enabled > 0.5`, so the absence is gated, and the
// classifier must voice it as a trace rather than the #1052 device-loss error.
// Every OTHER storage block the real shader reflects is fed here, which makes
// the feedback block the only possible unfed binding. Three arms per shader:
//   1. VT off: exactly one unfed binding, and it is not a required one;
//   2. feedback buffer bound (VT on): nothing unfed — arm 1 was binding 79;
//   3. drop the visible-node list as well: the unfed counter moves to two, so
//      arm 1's one is not a counter that never counts, and the required
//      counter still does not -- since #1533 the list is a reviewed, gated
//      absence too (every chunk draw runs without it; ClassifyMissingVulkanBuffer).
//      The required counter increments in the same branch as the unfed one,
//      gated only on that classification, whose Error cases
//      VulkanBufferBindingDiagnosticsTest pins; these terrain shaders declare
//      no other storage block for a draw to starve.
// Nothing here checks shading; the tessellation factors are all zero, and the
// draw only has to reach the root-data writer.
// =============================================================================
TEST_F(VulkanPassSuite, TerrainDrawWithTheVirtualTextureOffLeavesNoRequiredStorageBindingUnfed)
{
    constexpr u32 kSize = 32;
    VulkanFrameArena::Get().BeginFrame(0);
    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());

    struct TerrainArm
    {
        const char* Path;
        FramebufferAttachmentSpecification Attachments;
    };
    const std::array<TerrainArm, 2> arms{
        TerrainArm{ "assets/shaders/Terrain_PBR.glsl",
                    { FramebufferTextureFormat::RGBA16F, FramebufferTextureFormat::RED_INTEGER,
                      FramebufferTextureFormat::RG16F, FramebufferTextureFormat::RGBA16F,
                      FramebufferTextureFormat::RGBA16F, FramebufferTextureFormat::Depth } },
        TerrainArm{ "assets/shaders/Terrain_GBuffer.glsl",
                    { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::RGBA16F,
                      FramebufferTextureFormat::RGBA16F, FramebufferTextureFormat::RGBA16F,
                      FramebufferTextureFormat::RED_INTEGER, FramebufferTextureFormat::RGBA16F,
                      FramebufferTextureFormat::Depth } },
    };

    // TerrainVertex (32 B): Position, TexCoord, Normal — pulled from binding 57.
    const std::array<f32, 24> patchVertices{
        -0.9f,
        -0.9f,
        0.0f,
        0.0f,
        0.0f,
        0.0f,
        1.0f,
        0.0f, //
        0.9f,
        -0.9f,
        0.0f,
        1.0f,
        0.0f,
        0.0f,
        1.0f,
        0.0f, //
        -0.9f,
        0.9f,
        0.0f,
        0.0f,
        1.0f,
        0.0f,
        1.0f,
        0.0f,
    };
    u32 patchIndices[] = { 0u, 1u, 2u };
    auto patchVao = VertexArray::Create();
    auto patchVb = VertexBuffer::Create(const_cast<f32*>(patchVertices.data()), static_cast<u32>(sizeof(patchVertices)));
    patchVb->SetLayout({ { ShaderDataType::Float3, "a_Position" },
                         { ShaderDataType::Float2, "a_TexCoord" },
                         { ShaderDataType::Float3, "a_Normal" } });
    patchVao->AddVertexBuffer(patchVb);
    patchVao->SetIndexBuffer(IndexBuffer::Create(patchIndices, 3));

    auto& bindingState = VulkanBindingState::Get();
    for (const auto& arm : arms)
    {
        SCOPED_TRACE(arm.Path);
        auto shader = Shader::Create(arm.Path);
        ASSERT_TRUE(shader);
        ASSERT_EQ(shader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

        // Feed every storage block the shader declares except the feedback
        // buffer and the vertex pull (the VAO resolves that one).
        std::vector<Ref<StorageBuffer>> fed;
        bool declaresFeedback = false;
        bool declaresVisibleNodes = false;
        for (const auto& binding : static_cast<const VulkanShader&>(*shader).GetBindings())
        {
            if (binding.BindingKind != VulkanShaderBinding::Kind::StorageBuffer)
                continue;
            declaresVisibleNodes |= binding.Binding == ShaderBindingLayout::SSBO_TERRAIN_VISIBLE_NODES;
            if (binding.Binding == ShaderBindingLayout::SSBO_TERRAIN_VT)
            {
                declaresFeedback = true;
                continue;
            }
            if (binding.Binding == ShaderBindingLayout::SSBO_VERTEX_PULL)
                continue;
            const std::array<u32, 64> zeros{};
            auto buffer = StorageBuffer::Create(static_cast<u32>(sizeof(zeros)), binding.Binding);
            buffer->SetData(zeros.data(), static_cast<u32>(sizeof(zeros)));
            buffer->Bind();
            fed.push_back(buffer);
        }
        ASSERT_TRUE(declaresFeedback) << "the terrain shader no longer declares TerrainVTFeedback";
        ASSERT_TRUE(declaresVisibleNodes) << "the negative control needs TerrainVisibleNodes";
        ASSERT_EQ(bindingState.GetStorageBuffer(ShaderBindingLayout::SSBO_TERRAIN_VT), nullptr);
        ASSERT_EQ(bindingState.GetStorageBufferAddress(ShaderBindingLayout::SSBO_TERRAIN_VT), 0u);

        FramebufferSpecification spec;
        spec.Width = kSize;
        spec.Height = kSize;
        spec.Attachments = arm.Attachments;
        Ref<Framebuffer> framebuffer = Framebuffer::Create(spec);
        ASSERT_TRUE(framebuffer);

        const auto drawPatch = [&]()
        {
            framebuffer->Bind();
            RenderCommand::SetViewport(0, 0, kSize, kSize);
            RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
            RenderCommand::Clear();
            RenderCommand::DisableCulling();
            RenderCommand::SetDepthTest(true);
            shader->Bind();
            patchVao->Bind();
            RenderCommand::DrawIndexedPatches(patchVao, 3u, 3u);
            framebuffer->Unbind();
        };
        const auto submitAndCount = [&](u64& unfed, u64& required)
        {
            const u64 unfedBefore = api.GetUnfedStorageBindingCount();
            const u64 requiredBefore = api.GetUnfedRequiredStorageBindingCount();
            SubmitFrame(drawPatch);
            EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 1u) << "the patch draw never reached the root writer";
            unfed = api.GetUnfedStorageBindingCount() - unfedBefore;
            required = api.GetUnfedRequiredStorageBindingCount() - requiredBefore;
        };

        u64 unfed = 0;
        u64 required = 0;
        submitAndCount(unfed, required);
        EXPECT_EQ(unfed, 1u) << "VT off: the feedback block must be the one unfed storage binding";
        EXPECT_EQ(required, 0u) << "the gated TerrainVTFeedback absence was voiced as an ERROR (issue #1390)";

        auto feedback = StorageBuffer::Create(64u * sizeof(u32), ShaderBindingLayout::SSBO_TERRAIN_VT,
                                              StorageBufferUsage::DynamicCopy);
        feedback->Bind();
        submitAndCount(unfed, required);
        EXPECT_EQ(unfed, 0u) << "with the feedback buffer bound nothing may be unfed";
        EXPECT_EQ(required, 0u);
        feedback->Unbind();

        for (const auto& buffer : fed)
        {
            if (buffer->GetBinding() == ShaderBindingLayout::SSBO_TERRAIN_VISIBLE_NODES)
                buffer->Unbind();
        }
        submitAndCount(unfed, required);
        EXPECT_EQ(unfed, 2u) << "negative control: feedback AND visible nodes unfed";
        EXPECT_EQ(required, 0u) << "TerrainVisibleNodes is a reviewed absence in the terrain vertex stages (#1533): "
                                   "every chunk draw runs without the list";

        for (const auto& buffer : fed)
            buffer->Unbind();
    }
}

// =============================================================================
// FinalRenderPass — the swapchain import (#691, the LAST pass).
//
// Every other pass in the suite renders into a VulkanFramebuffer the graph
// owns. This one targets "the default framebuffer", which on GL is a fixed
// object (name 0) and on Vulkan is a DIFFERENT image every frame — whichever
// vkAcquireNextImageKHR just handed the swap loop. VulkanContext publishes
// that image for the duration of one recording (SetFrameBackbuffer) and
// BindDefaultFramebuffer resolves to it.
//
// WINDOWLESS PROOF: the publication needs exactly three things from its image
// — an RHI identity, a VulkanImageInfoRegistry entry (format/aspect) and an
// attachment view — and a plain colour attachment carries all three, created
// the same way the swapchain images are registered. So a framebuffer's own
// attachment stands in for the acquired image and the seam is provable with no
// surface, no swapchain and no window. What this canNOT prove is the surface
// half (acquire/present semaphores, the PRESENT_SRC layout actually being
// accepted by the presentation engine) — that is what the live run is for.
//
// Two arms, because the pass has two exits:
//  1. with a resolvable input: clear + fullscreen blit reach the backbuffer;
//  2. with NO input: the pass clears and RETURNS. GL clears eagerly, this
//     backend folds a clear into the next draw's loadOp — so a clear with no
//     draw behind it used to leave the presented image undefined. Arm 2 pins
//     FinalizeBackbufferForPresent materialising it.
// =============================================================================
TEST_F(VulkanPassSuite, FinalPassBlitsThroughTheDefaultFramebufferIntoThePublishedBackbuffer)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    // The stand-in backbuffer (see the header comment).
    FramebufferSpecification backbufferSpec;
    backbufferSpec.Width = kSize;
    backbufferSpec.Height = kSize;
    backbufferSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    Ref<Framebuffer> backbufferOwner = Framebuffer::Create(backbufferSpec);
    ASSERT_TRUE(backbufferOwner) << "stand-in backbuffer creation failed";
    auto* vkBackbufferOwner = static_cast<VulkanFramebuffer*>(backbufferOwner.Raw());
    Ref<VulkanTexture2D> backbufferImage = vkBackbufferOwner->GetColorAttachmentImage(0);
    ASSERT_TRUE(backbufferImage);
    const VkImageView backbufferView = backbufferImage->GetOrCreateAttachmentView();
    ASSERT_NE(backbufferView, VK_NULL_HANDLE);
    const RHI::ResourceHandle backbufferHandle = backbufferImage->GetRHIHandle();
    ASSERT_TRUE(backbufferHandle.IsValid());

    // A VERTICALLY ASYMMETRIC pattern, because the thing most likely to be
    // wrong about "the frame reached the screen" is which way up it is:
    // every off-screen target is TOP-DOWN under Vulkan (ADR 0011 amendment
    // (85)), the same order the swapchain displays, so the present blit must
    // preserve rows — and only an asymmetric pattern can catch a stray flip.
    // A solid colour cannot see that; two stacked bands can.
    // Neither band is a colour any clear path here produces, so "the blit
    // landed" and "something cleared" can never be confused either.
    constexpr u8 kTopR = 40;
    constexpr u8 kTopG = 180;
    constexpr u8 kTopB = 90;
    constexpr u8 kBottomR = 200;
    constexpr u8 kBottomG = 60;
    constexpr u8 kBottomB = 30;
    TArray64<u8> bandRgba(static_cast<sizet>(kSize) * kSize * 4);
    for (u32 y = 0; y < kSize; ++y)
    {
        const bool firstHalf = y < kSize / 2u;
        for (u32 x = 0; x < kSize; ++x)
        {
            const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
            bandRgba[i + 0] = firstHalf ? kTopR : kBottomR;
            bandRgba[i + 1] = firstHalf ? kTopG : kBottomG;
            bandRgba[i + 2] = firstHalf ? kTopB : kBottomB;
            bandRgba[i + 3] = 255;
        }
    }
    TextureSpecification bandSpec;
    bandSpec.Width = kSize;
    bandSpec.Height = kSize;
    bandSpec.Format = ImageFormat::RGBA8;
    auto patternInput = Texture2D::Create(bandSpec);
    ASSERT_NE(patternInput, nullptr);
    patternInput->SetData(bandRgba.GetData(), static_cast<u32>(bandRgba.Num()));
    auto blitShader = Shader::Create("assets/shaders/FullscreenBlit.glsl");
    ASSERT_TRUE(blitShader);
    ASSERT_EQ(blitShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    // FullscreenBlit's fragment reads DRSParams@33 — both the producer's copy
    // and FinalRenderPass's own. Defaults are the DRS-inactive (1,1).
    DRSUBOData drsData{};
    auto drsUbo = UniformBuffer::Create(sizeof(DRSUBOData), 33);
    drsUbo->SetData(&drsData, sizeof(drsData));

    auto finalPass = Ref<FinalRenderPass>::Create();
    FramebufferSpecification initSpec;
    initSpec.Width = kSize;
    initSpec.Height = kSize;
    initSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    finalPass->Init(initSpec);
    finalPass->SetupFramebuffer(kSize, kSize);

    auto producer = Ref<PatternProducerPass>::Create(patternInput, blitShader);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());

    // --- Arm 1: producer -> FinalRenderPass -> the published backbuffer -----
    RenderGraph graph;
    graph.SetTransientMaterializationEnabled(true);

    RGResourceDesc fbDesc;
    fbDesc.Kind = RGResourceHandle::Kind::Framebuffer;
    fbDesc.Format = RGResourceFormat::RGBA8UNorm;
    fbDesc.Width = kSize;
    fbDesc.Height = kSize;

    // The producer's target is CALLER-BACKED so the chain's own row order can
    // be read back and compared against the presented image — the orientation
    // contract below is stated as a relation between the two, which is
    // convention-free (it holds whatever GL's texture-row convention is).
    FramebufferSpecification chainSpec;
    chainSpec.Width = kSize;
    chainSpec.Height = kSize;
    chainSpec.Attachments = { FramebufferTextureFormat::RGBA8 };
    Ref<Framebuffer> chainFramebuffer = Framebuffer::Create(chainSpec);
    ASSERT_TRUE(chainFramebuffer);

    auto& blackboard = graph.GetBlackboard();
    blackboard.Post.PostProcessColor =
        graph.DeclareTransientFramebuffer(ResourceNames::PostProcessColor, fbDesc, chainFramebuffer);

    graph.AddNode(producer);
    graph.AddNode(finalPass);
    graph.SetFinalPass("FinalRenderPass");
    graph.BuildFrameGraph();

    bool armOneFinalized = false;
    SubmitFrame(
        [&]()
        {
            // The publication is recording-scoped: VulkanContext does exactly
            // this between BeginRecording and the callback.
            api.SetFrameBackbuffer(backbufferHandle, backbufferView, kSize, kSize);
            graph.Execute();
            armOneFinalized = api.FinalizeBackbufferForPresent(true);

            // The present layout is where the real frame ends; the readback
            // path wants the steady-state sampled layout, so walk both images
            // on.
            std::array<RHI::Barrier, 2> toSampled{};
            toSampled[0].Resource = backbufferHandle;
            toSampled[0].Range.MipCount = 1u;
            toSampled[0].Range.LayerCount = 1u;
            toSampled[0].Before = RHI::Access::Present;
            toSampled[0].After = RHI::Access::ShaderSampleRead;
            toSampled[1].Resource = chainFramebuffer->GetColorAttachmentHandle(0);
            toSampled[1].Range.MipCount = 1u;
            toSampled[1].Range.LayerCount = 1u;
            toSampled[1].Before = RHI::Access::ColorAttachmentWrite;
            toSampled[1].After = RHI::Access::ShaderSampleRead;
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span<const RHI::Barrier>{ toSampled });
        });

    EXPECT_TRUE(producer->DidDraw) << "the producer pass early-returned";
    for (const auto& failure : graph.GetResolveFailures())
    {
        ADD_FAILURE() << "FinalRenderPass: resolve failure pass='" << failure.PassName.ToView() << "' reason='"
                      << failure.Reason.ToView() << "' x" << failure.Count;
    }
    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 2u)
        << "the producer's blit and the final blit must BOTH record — a final blit dropped for want of a "
           "target is exactly the bug the swapchain import fixes";
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u) << "a draw dropped silently";
    EXPECT_TRUE(armOneFinalized) << "the frame never touched the backbuffer";

    TArray64<u8> presented;
    ASSERT_TRUE(backbufferImage->GetData(presented, 0)) << "backbuffer readback failed";
    ASSERT_EQ(presented.Num(), static_cast<sizet>(kSize) * kSize * 4);
    TArray64<u8> chain;
    auto* vkChain = static_cast<VulkanFramebuffer*>(chainFramebuffer.Raw());
    ASSERT_TRUE(vkChain->GetColorAttachmentImage(0) != nullptr &&
                vkChain->GetColorAttachmentImage(0)->GetData(chain, 0))
        << "chain framebuffer readback failed";
    ASSERT_EQ(chain.Num(), presented.Num());

    const auto texel = [&](const TArray64<u8>& image, u32 x, u32 y, u32 channel)
    { return static_cast<int>(image[(static_cast<sizet>(y) * kSize + x) * 4 + channel]); };

    // Content: both bands survived the two blits (no clear, no black frame).
    {
        const int topBandRed = texel(presented, 64, 8, 0);
        const int bottomBandRed = texel(presented, 64, kSize - 9, 0);
        EXPECT_NE(topBandRed, bottomBandRed)
            << "the presented image is a flat colour — the two-band pattern did not survive the chain";
        const bool bandsPresent =
            (std::abs(topBandRed - kTopR) <= 2 && std::abs(bottomBandRed - kBottomR) <= 2) ||
            (std::abs(topBandRed - kBottomR) <= 2 && std::abs(bottomBandRed - kTopR) <= 2);
        EXPECT_TRUE(bandsPresent) << "presented bands are " << topBandRed << " / " << bottomBandRed
                                  << ", neither authored colour";
    }

    // ORIENTATION: the presented image PRESERVES the chain's row order — the
    // contract since #691 (ADR 0011 amendment (85)), inverting the
    // mirror that used to live here. The (59) seam's clip-y negation
    // lands every rasterized target TOP-DOWN under Vulkan and passthrough
    // hops preserve that (the live inventory measured every archetype
    // agreeing), so the chain's row 0 IS the top of the picture, exactly what
    // the swapchain displays at the top: the final blit must not flip. The
    // mirror was derived from a chain believed to be GL-ordered and
    // nothing displayed the graph through this path since (the editor
    // composites via ImGui; the runtime was Vulkan-gated) — (67)'s rule that
    // orientation is a window-only proof, twice over. Note the CHAIN here was
    // seeded from a CPU upload, whose memory rows pass through the passthrough
    // hops unchanged; the assertion is a pure memory-order relation either way.
    for (const u32 row : { 2u, 30u, 64u, 100u, kSize - 3u })
    {
        for (const u32 channel : { 0u, 1u, 2u })
        {
            EXPECT_NEAR(texel(presented, 64, row, channel), texel(chain, 64, row, channel), 2)
                << "presented row " << row << " must equal chain row " << row << " (channel " << channel << ")";
        }
    }

    // --- Arm 2: the clear-only exit ----------------------------------------
    // FinalRenderPass with no resolvable input clears and returns. Recorded
    // by hand rather than through a second graph so the assertion is about
    // the BACKEND contract (a pending clear with no draw behind it) and not
    // about how a graph with no producer culls.
    bool armTwoFinalized = false;
    SubmitFrame(
        [&]()
        {
            api.SetFrameBackbuffer(backbufferHandle, backbufferView, kSize, kSize);
            RenderCommand::BindDefaultFramebuffer();
            RenderCommand::SetViewport(0, 0, kSize, kSize);
            RenderCommand::SetClearColor({ 1.0f, 0.0f, 0.0f, 1.0f });
            RenderCommand::Clear();
            // No draw — the FinalRenderPass "missing input" exit.
            armTwoFinalized = api.FinalizeBackbufferForPresent(true);

            RHI::Barrier toSampled{};
            toSampled.Resource = backbufferHandle;
            toSampled.Range.BaseMip = 0u;
            toSampled.Range.MipCount = 1u;
            toSampled.Range.BaseLayer = 0u;
            toSampled.Range.LayerCount = 1u;
            toSampled.Before = RHI::Access::Present;
            toSampled.After = RHI::Access::ShaderSampleRead;
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
        });

    EXPECT_TRUE(armTwoFinalized)
        << "a clear-only frame must still count as rendered — otherwise the backend's clear fallback "
           "silently replaces the pass's own clear colour";
    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 0u) << "arm 2 records no draw by construction";

    TArray64<u8> cleared;
    ASSERT_TRUE(backbufferImage->GetData(cleared, 0)) << "backbuffer readback failed";
    ASSERT_EQ(cleared.Num(), presented.Num());
    const auto clearedTexel = [&](u32 x, u32 y, u32 channel)
    { return static_cast<int>(cleared[(static_cast<sizet>(y) * kSize + x) * 4 + channel]); };
    for (const auto& [x, y] : { std::pair<u32, u32>{ 4, 4 }, { 64, 64 }, { 123, 123 } })
    {
        EXPECT_GE(clearedTexel(x, y, 0), 250) << "clear-only frame (" << x << "," << y << ") must be red";
        EXPECT_LE(clearedTexel(x, y, 1), 5) << "clear-only frame (" << x << "," << y << ") must be red";
        EXPECT_LE(clearedTexel(x, y, 2), 5) << "clear-only frame (" << x << "," << y << ") must be red";
    }

    EXPECT_EQ(api.GetUnimplementedStubHitCount(), 0u);
}

// =============================================================================
// Issue #691 — the compute bare-uniform sweep.
//
// GLSL-for-Vulkan forbids a non-opaque uniform outside a block, so every
// `uniform float u_Foo;` in a .comp was a HARD SPIR-V compile error on the
// Vulkan route ("'non-opaque uniforms outside a block' : not allowed"), and
// VulkanComputeShader::Set* is a deliberate no-op — so a shader that somehow
// did compile would still read zeros. A live --rhi=vulkan editor run showed 13
// compute programs failing outright, taking GPU particles, virtual geometry,
// Forward+ light culling, snow, wind and terrain erosion with them.
//
// The two tests below are the sweep's contract, and they are deliberately of
// two different kinds:
//
//  * the device-gated one PROVES the fix — every migrated shader really goes
//    through shaderc(vulkan_1_4) and produces a valid program;
//  * the headless one STOPS THE DEBT RETURNING — it is a pure text scan, so it
//    runs in CI with no GPU at all and fails the moment someone reintroduces a
//    default-block uniform into one of these files.
//
// Neither one is redundant: a text scan cannot prove the SPIR-V compiles, and a
// device-gated test SKIPs on every machine CI actually runs on.
// =============================================================================

namespace
{
    // The files this sweep migrated. Each declares exactly one pass-owned
    // std140 block (some SHARE one block across the sibling shaders of a
    // system — see UBOStructures in ShaderBindingLayout.h for which). The
    // remaining tail (CloudNoise/CloudShadow, the three Ocean FFT passes,
    // Precipitation_Feed) carried the identical debt but never appeared in the
    // live log — their passes never ran in that session.
    constexpr const char* kMigratedComputeShaders[] = {
        "assets/shaders/compute/Particle_Simulate.comp",
        "assets/shaders/compute/Particle_Emit.comp",
        "assets/shaders/compute/Particle_Compact.comp",
        "assets/shaders/compute/Wind_Generate.comp",
        "assets/shaders/compute/Snow_Accumulate.comp",
        "assets/shaders/compute/Snow_Deform.comp",
        "assets/shaders/compute/Terrain_Erosion.comp",
        "assets/shaders/compute/LightCulling.comp",
        "assets/shaders/compute/VirtualClusterCull.comp",
        "assets/shaders/compute/VirtualClusterRaster.comp",
        "assets/shaders/compute/VirtualRasterArgs.comp",
        "assets/shaders/compute/VirtualDebugColorize.comp",
        "assets/shaders/compute/InstanceOcclusionCull.comp",
        "assets/shaders/compute/InstanceFrustumCull.comp",
        // Issue #691 — the sweep's completion.
        "assets/shaders/compute/CloudNoise_Generate.comp",
        "assets/shaders/compute/CloudShadow_Generate.comp",
        "assets/shaders/compute/Ocean_SpectrumEvolve.comp",
        "assets/shaders/compute/Ocean_FFTButterfly.comp",
        "assets/shaders/compute/Ocean_Assemble.comp",
        "assets/shaders/compute/Precipitation_Feed.comp",
        "assets/shaders/compute/ReflectionProbeCull.comp",
        // Issue #713 — the GPU prefix-sum primitive and the particle
        // compaction retrofitted onto it. Not part of the original sweep (they
        // never had bare uniforms), but they belong to the same contract this
        // test enforces: a pass-owned std140 block compiled through the REAL
        // Vulkan compute path. PrefixSum_Scan additionally pulls in
        // include/PrefixSum.glsl, so this is what proves the shared-memory scan
        // and its barriers survive shaderc's Vulkan target, not just GL's
        // native compiler.
        "assets/shaders/compute/PrefixSum_Scan.comp",
        "assets/shaders/compute/PrefixSum_AddBlockOffsets.comp",
        "assets/shaders/compute/Particle_CompactScatter.comp",
        // Issue #967 — the boat/actor wake foam field. Also never had bare
        // uniforms (it was written under this contract rather than migrated to
        // it), and listed here for the same reason as the prefix-sum pair: this
        // is the CROSS-BACKEND acceptance criterion for the feature. GL and
        // Vulkan must behave equivalently, and the only way that can silently
        // fail is the compute program not existing on one of them — which does
        // not error at the call site, it just leaves the field permanently
        // black and the wake permanently absent on that backend.
        //
        // It also carries something none of the others do: a fixed-size array
        // of structs in its std140 block. Compiling it through shaderc is what
        // proves that array's stride survives the Vulkan target, not only GL's
        // native compiler.
        "assets/shaders/compute/WaterDisturbance_Update.comp",
    };
} // namespace

// The decisive check: each migrated .comp compiles through the REAL Vulkan
// compute path (shaderc -> SPIR-V -> VkShaderModule + compute pipeline). Before
// the sweep every one of these returned an invalid program.
TEST_F(VulkanPassSuite, MigratedComputeShadersCompileOnVulkan)
{
    ASSERT_EQ(RendererAPI::GetAPI(), RendererAPI::API::Vulkan)
        << "the fixture must have switched the process-global backend to Vulkan";

    std::vector<std::string> failures;
    for (const char* path : kMigratedComputeShaders)
    {
        Ref<ComputeShader> shader = ComputeShader::Create(path);
        if (!shader || !shader->IsValid())
            failures.emplace_back(path);
    }

    // VirtualClusterRaster_Int64 — the define-injected variant of
    // VirtualClusterRaster.comp — is DELIBERATELY NOT BUILT HERE, and the reason
    // is worth writing down because it looks like a gap.
    //
    // It appeared in the live log under its own name, for the same bare-uniform
    // reason as the rest; that half is fixed and is covered twice over — the
    // block lives in the shared source, so the base variant compiling above
    // proves it parses, and the ratchet below proves the file declares no bare
    // uniform in either variant.
    //
    // What building it here would additionally exercise is a DIFFERENT contract
    // that this sweep does not own and currently does not hold: the module
    // declares the SPIR-V `Int64` capability (it uses uint64_t), which requires
    // VkPhysicalDeviceFeatures::shaderInt64 — a separate feature from the
    // shaderBufferInt64Atomics that VulkanDevice enables and that
    // RenderCommand::SupportsInt64ShaderAtomics() reports. So on this backend
    // the facade answers "yes, use the 64-bit path", vkCreateShaderModule then
    // raises VUID-VkShaderModuleCreateInfo-pCode-08740, and production falls
    // back to the portable two-pass raster with a warning. Attempting it here
    // would fail this test on that unrelated device-feature gap AND trip the
    // fixture's zero-validation-error teardown, turning a bare-uniform gate into
    // a permanent red for something a Platform/Vulkan/ change has to fix.

    std::string joined;
    for (const auto& f : failures)
    {
        joined += "\n  " + f;
    }
    EXPECT_TRUE(failures.empty())
        << failures.size() << " migrated compute shader(s) still fail to compile on Vulkan:" << joined
        << "\nCheck OloEngine.log for the glslang diagnostic. A 'non-opaque uniforms outside a block' "
           "error means a bare uniform came back (issue #691).";
}

// The ratchet. Pure text, no device: fails on any machine the moment a
// default-block uniform reappears in a migrated file. glslang rejects a
// default-block uniform regardless of leading whitespace, so the line is
// TRIMMED before matching — an earlier column-0-only test would have missed an
// indented `    uniform float u_Foo;`. An opaque uniform always carries a
// `layout(binding = N)` prefix, so it never begins the trimmed line.
TEST(VulkanComputeBareUniformSweep, MigratedComputeShadersDeclareNoBareUniforms)
{
    ASSERT_TRUE(ChangeToOloEditorDir()) << "OloEditor/ not found from the test cwd";

    std::vector<std::string> offenders;
    for (const char* path : kMigratedComputeShaders)
    {
        std::ifstream file{ path };
        ASSERT_TRUE(file.is_open()) << "could not open " << path;
        std::string line;
        u32 lineNumber = 0;
        while (std::getline(file, line))
        {
            ++lineNumber;
            const auto firstNonSpace = line.find_first_not_of(" \t");
            const std::string_view trimmed =
                firstNonSpace == std::string::npos ? std::string_view{} : std::string_view{ line }.substr(firstNonSpace);
            // "uniform" followed by any whitespace — a tab separator counts.
            if (trimmed.starts_with("uniform") && trimmed.size() > 7 &&
                (trimmed[7] == ' ' || trimmed[7] == '\t'))
            {
                offenders.emplace_back(std::string(path) + ":" + std::to_string(lineNumber) + " -> " + line);
            }
        }
    }

    std::string joined;
    for (const auto& o : offenders)
    {
        joined += "\n  " + o;
    }
    EXPECT_TRUE(offenders.empty())
        << "default-block uniform(s) reintroduced into a shader the #691 sweep migrated:" << joined
        << "\nThe Vulkan SPIR-V route rejects these outright and VulkanComputeShader::Set* is a no-op "
           "there — move the value into the shader's pass-owned std140 block instead.";
}

// =============================================================================
// ReadTextureSubImage / ReadTextureImage (#691b): the MCP diagnostics
// readback spine — olo_screenshot / olo_render_capture_target, thumbnail
// capture, the probe bakers and entity picking all lower onto these. Pins
// three contracts: the identity path returns the uploaded bytes verbatim
// (rows unflipped — glGetTextureSubImage semantics), the conversion path
// decodes native texels to the caller's float format, and a sub-region read
// addresses texels in image coordinates.
// =============================================================================
TEST_F(VulkanPassSuite, ReadTextureSubImageReadsBackUploadedTexelsWithConversion)
{
    constexpr u32 kSize = 8;
    VulkanFrameArena::Get().BeginFrame(0);

    TextureSpecification spec;
    spec.Width = kSize;
    spec.Height = kSize;
    spec.Format = ImageFormat::RGBA8;
    spec.GenerateMips = false;
    auto texture = Texture2D::Create(spec);
    ASSERT_NE(texture, nullptr);

    TArray64<u8> texels(static_cast<sizet>(kSize) * kSize * 4u);
    for (u32 y = 0; y < kSize; ++y)
    {
        for (u32 x = 0; x < kSize; ++x)
        {
            u8* t = texels.GetData() + (static_cast<sizet>(y) * kSize + x) * 4u;
            t[0] = static_cast<u8>(x * 16u);
            t[1] = static_cast<u8>(y * 16u);
            t[2] = 128u;
            t[3] = 255u;
        }
    }
    texture->SetData(texels.GetData(), static_cast<u32>(texels.Num()));

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    // Identity: RGBA8 image read as RGBA8 — byte-exact, no row flip.
    TArray64<u8> identity(texels.Num(), 0u);
    ASSERT_TRUE(api.ReadTextureSubImage(texture->GetRHIHandle(), 0, 0, 0, 0, kSize, kSize, 1u,
                                        RHI::Format::RGBA8UNorm, identity.Num(), identity.GetData()));
    EXPECT_EQ(identity, texels) << "identity readback must return the uploaded bytes verbatim";

    // Conversion: the render-graph/MCP capture shape — any attachment read
    // as floats.
    std::vector<f32> floats(static_cast<sizet>(kSize) * kSize * 4u, -1.0f);
    ASSERT_TRUE(api.ReadTextureSubImage(texture->GetRHIHandle(), 0, 0, 0, 0, kSize, kSize, 1u,
                                        RHI::Format::RGBA32Float, floats.size() * sizeof(f32), floats.data()));
    const sizet probe = (static_cast<sizet>(5) * kSize + 3) * 4u; // texel (3, 5)
    EXPECT_NEAR(floats[probe + 0], 48.0f / 255.0f, 1.0e-6f);
    EXPECT_NEAR(floats[probe + 1], 80.0f / 255.0f, 1.0e-6f);
    EXPECT_NEAR(floats[probe + 2], 128.0f / 255.0f, 1.0e-6f);
    EXPECT_NEAR(floats[probe + 3], 1.0f, 1.0e-6f);

    // Sub-region: 2x2 at (4, 2), image coordinates.
    TArray64<u8> region(2u * 2u * 4u, 0u);
    ASSERT_TRUE(api.ReadTextureSubImage(texture->GetRHIHandle(), 0, 4, 2, 0, 2u, 2u, 1u,
                                        RHI::Format::RGBA8UNorm, region.Num(), region.GetData()));
    EXPECT_EQ(region[0], 64u) << "region texel (0,0) must be image texel (4,2).r";
    EXPECT_EQ(region[1], 32u) << "region texel (0,0) must be image texel (4,2).g";
    EXPECT_EQ(region[4], 80u) << "region texel (1,0) must be image texel (5,2).r";

    // Whole-level convenience wrapper sizes the read from the registry extent.
    TArray64<u8> whole(texels.Num(), 0u);
    ASSERT_TRUE(api.ReadTextureImage(texture->GetRHIHandle(), 0, RHI::Format::RGBA8UNorm, whole.Num(),
                                     whole.GetData()));
    EXPECT_EQ(whole, texels);

    // Half-float client contract (#691): the GL facade takes f32 PER
    // CHANNEL for the 16F formats and converts driver-side — this backend
    // must convert CPU-side, not size-assert (SlugFontProcessor's RGBA16F
    // curve texture crashed the first Vulkan play of a scene with UI text)
    // and not reinterpret f32 bits as halves. Round-trip through the float
    // readback proves both the accepted size and the converted values.
    TextureSpecification halfSpec;
    halfSpec.Width = 2;
    halfSpec.Height = 2;
    halfSpec.Format = ImageFormat::RGBA16F;
    halfSpec.GenerateMips = false;
    auto halfTexture = Texture2D::Create(halfSpec);
    ASSERT_NE(halfTexture, nullptr);
    const std::array<f32, 16> halfClient{ 0.25f, 0.5f, 0.75f, 1.0f, 2.0f, 4.0f, -1.0f, 0.0f,
                                          8.0f, 16.0f, 0.1f, 1.0f, -0.5f, 0.0f, 1.5f, 1.0f };
    halfTexture->SetData(const_cast<f32*>(halfClient.data()), static_cast<u32>(halfClient.size() * sizeof(f32)));
    std::vector<f32> halfBack(halfClient.size(), -99.0f);
    ASSERT_TRUE(api.ReadTextureSubImage(halfTexture->GetRHIHandle(), 0, 0, 0, 0, 2u, 2u, 1u,
                                        RHI::Format::RGBA32Float, halfBack.size() * sizeof(f32), halfBack.data()));
    for (sizet i = 0; i < halfClient.size(); ++i)
    {
        // Half precision: ~11 bits of mantissa — 1e-2 covers every value above.
        EXPECT_NEAR(halfBack[i], halfClient[i], 1.0e-2f) << "texel float " << i;
    }

    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore)
        << "the readback family must not fall through to a stub anymore";
}

// =============================================================================
// Command-ordered SSBO SetData (#691): the batched-instance archetype.
//
// CommandDispatch::DrawMeshInstanced re-uploads the ONE shared
// ModelInstanceBuffer (SSBO 15) before every batch and records the draw
// between the writes. GL executes upload/draw in command order; on Vulkan the
// draws execute at submit, so with a life-stable buffer address every draw in
// the frame read the LAST upload — which emptied every auto-batched instanced
// draw in the sandbox scenes (spheres/cubes vanished while unique-mesh draws
// survived; found by the screenshot parity gate, root-caused
// through an all-far-plane SceneDepth capture). VulkanStorageBuffer::SetData
// now snapshots the written range into the frame arena and draws embed the
// snapshot's address (GetRootDataAddress), so each recorded draw keeps the
// bytes that were current when it was recorded.
//
// The tenant is the archetype in miniature: one SSBO at binding 15, upload a
// LEFT transform, draw, upload a RIGHT transform, draw — both quads must land.
// Under last-write-wins ordering the first draw also reads RIGHT and the left
// half stays background.
// =============================================================================
TEST_F(VulkanPassSuite, InterleavedInstanceBufferUploadsKeepCommandOrderAcrossDraws)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    auto lightCubeShader = Shader::Create("assets/shaders/LightCube.glsl");
    ASSERT_TRUE(lightCubeShader);
    ASSERT_EQ(lightCubeShader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    // A flat quad in the engine Vertex shape (32 B: pos3 @0, normal3 @12,
    // uv2 @24) — the stride LightCube's pull branch hard-codes (8 floats).
    const f32 quadVertices[] = {
        -0.5f,
        -0.5f,
        0.0f,
        0.0f,
        0.0f,
        1.0f,
        0.0f,
        0.0f, // bottom-left
        0.5f,
        -0.5f,
        0.0f,
        0.0f,
        0.0f,
        1.0f,
        1.0f,
        0.0f, // bottom-right
        0.5f,
        0.5f,
        0.0f,
        0.0f,
        0.0f,
        1.0f,
        1.0f,
        1.0f, // top-right
        -0.5f,
        0.5f,
        0.0f,
        0.0f,
        0.0f,
        1.0f,
        0.0f,
        1.0f, // top-left
    };
    u32 quadIndices[] = { 0u, 1u, 2u, 2u, 3u, 0u };
    auto vao = VertexArray::Create();
    auto quadVB = VertexBuffer::Create(quadVertices, sizeof(quadVertices));
    quadVB->SetLayout({ { ShaderDataType::Float3, "a_Position" },
                        { ShaderDataType::Float3, "a_Normal" },
                        { ShaderDataType::Float2, "a_TexCoord" } });
    vao->AddVertexBuffer(quadVB);
    vao->SetIndexBuffer(IndexBuffer::Create(quadIndices, 6));

    ShaderBindingLayout::CameraUBO cameraData{};
    cameraData.ViewProjection = glm::mat4(1.0f);
    cameraData.View = glm::mat4(1.0f);
    cameraData.Projection = glm::mat4(1.0f);
    cameraData.Position = glm::vec3(0.0f);
    cameraData.PrevViewProjection = glm::mat4(1.0f);
    cameraData.RenderOrigin = glm::vec3(0.0f);
    auto cameraUbo = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA);
    cameraUbo->SetData(&cameraData, ShaderBindingLayout::CameraUBO::GetSize());

    // Quad scaled to 0.8 wide and shifted -0.5 / +0.5: LEFT spans x NDC
    // [-0.9, -0.1], RIGHT [0.1, 0.9]; both span y [-0.4, 0.4]. The strip
    // between them stays background under EITHER ordering, so the probe set
    // separates the two behaviours unambiguously.
    const auto makeInstance = [](f32 xShift)
    {
        InstanceData inst{};
        inst.Transform = glm::translate(glm::mat4(1.0f), { xShift, 0.0f, 0.0f }) *
                         glm::scale(glm::mat4(1.0f), { 0.8f, 0.8f, 1.0f });
        inst.Normal = glm::mat4(1.0f);
        inst.PrevTransform = inst.Transform;
        return inst;
    };
    const InstanceData leftInstance = makeInstance(-0.5f);
    const InstanceData rightInstance = makeInstance(0.5f);

    FramebufferSpecification sceneSpec;
    sceneSpec.Width = kSize;
    sceneSpec.Height = kSize;
    sceneSpec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::Depth };
    Ref<Framebuffer> sceneFramebuffer = Framebuffer::Create(sceneSpec);
    ASSERT_TRUE(sceneFramebuffer);

    auto& arena = VulkanFrameArena::Get();
    const u32 oversized = static_cast<u32>(arena.GetSlotCapacityBytes() / sizeof(InstanceData)) + 1u;
    for (const u32 count : { 1u, oversized })
    {
        SCOPED_TRACE(count);
        arena.BeginFrame(0);
        const u64 failures = arena.GetOverflowCount();
        const u64 refused = VulkanStorageBuffer::GetSnapshotRefusedCount();
        const auto bytes = static_cast<u32>(count * sizeof(InstanceData));
        auto instanceSSBO = StorageBuffer::Create(bytes, ShaderBindingLayout::SSBO_INSTANCE_DATA,
                                                  StorageBufferUsage::DynamicDrawExactUpload);
        std::vector<InstanceData> instances(count);
        SubmitFrame(
            [&]()
            {
                sceneFramebuffer->Bind();
                RenderCommand::SetViewport(0, 0, kSize, kSize);
                RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
                RenderCommand::Clear();
                RenderCommand::SetDepthTest(false);
                RenderCommand::SetDepthMask(false);
                RenderCommand::SetBlendState(false);
                RenderCommand::DisableCulling();

                lightCubeShader->Bind();
                vao->Bind();

                // The archetype: write, draw, write, draw — same buffer object.
                instances.front() = leftInstance;
                instanceSSBO->SetData(instances.data(), bytes);
                instanceSSBO->Bind();
                RenderCommand::DrawIndexed(vao, 6);

                instances.front() = rightInstance;
                instanceSSBO->SetData(instances.data(), bytes);
                instanceSSBO->Bind();
                RenderCommand::DrawIndexed(vao, 6);

                RHI::Barrier toSampled{};
                toSampled.Resource = sceneFramebuffer->GetColorAttachmentHandle(0);
                toSampled.Before = RHI::Access::ColorAttachmentWrite;
                toSampled.After = RHI::Access::ShaderSampleRead;
                api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 });
            });

        EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 2u);
        EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);

        TArray64<u8> rendered;
        auto* vkScene = static_cast<VulkanFramebuffer*>(sceneFramebuffer.Raw());
        ASSERT_TRUE(vkScene->GetColorAttachmentImage(0)->GetData(rendered, 0));
        ASSERT_EQ(rendered.Num(), static_cast<sizet>(kSize) * kSize * 4);

        const auto px = [&](u32 x, u32 y)
        {
            const sizet i = (static_cast<sizet>(y) * kSize + x) * 4;
            return std::array<int, 3>{ rendered[i], rendered[i + 1], rendered[i + 2] };
        };

        // LightCube writes solid white. Centres: LEFT x NDC -0.5 -> column 32,
        // RIGHT +0.5 -> column 96, both row 64 (y-symmetric quads, so either row
        // orientation covers them).
        EXPECT_EQ(px(32, 64)[0], 255)
            << "the FIRST draw must render the transform uploaded BEFORE it (command-ordered SetData) — "
               "a black left quad means every draw read the frame's final upload";
        EXPECT_EQ(px(96, 64)[0], 255) << "the second draw must render the transform uploaded before it";
        EXPECT_EQ(px(64, 64)[0], 0) << "the strip between the quads keeps the clear";
        EXPECT_EQ(px(5, 5)[0], 0) << "corner background keeps the clear";

        EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore);
        EXPECT_EQ(arena.GetOverflowCount(), failures);
        EXPECT_EQ(VulkanStorageBuffer::GetSnapshotRefusedCount(), refused);
    }
}

TEST_F(VulkanPassSuite, FirstVertexStreamRewriteKeepsBothRecordedDraws)
{
    constexpr u32 kSize = 128;
    VulkanFrameArena::Get().BeginFrame(0);
    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    auto shader = Shader::Create("assets/shaders/tests/UploadOrderingProbe.glsl");
    ASSERT_TRUE(shader);
    ASSERT_EQ(shader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    // The first upload is to an empty buffer. The old second-write detector
    // gave the first draw the persistent address, which the second upload
    // overwrote before submission.
    struct Vertex
    {
        f32 X, Y, R, G;
    };
    const Vertex left[] = { { -0.9f, -0.8f, 0.6f, 0.0f },
                            { -0.1f, -0.8f, 0.6f, 0.0f },
                            { -0.5f, 0.8f, 0.6f, 0.0f } };
    const Vertex right[] = { { 0.1f, -0.8f, 0.0f, 0.7f },
                             { 0.9f, -0.8f, 0.0f, 0.7f },
                             { 0.5f, 0.8f, 0.0f, 0.7f } };
    auto vao = VertexArray::Create();
    auto vb = VertexBuffer::Create(sizeof(left));
    vb->SetLayout({ { ShaderDataType::Float2, "a_Position" }, { ShaderDataType::Float2, "a_Colour" } });
    vao->AddVertexBuffer(vb);
    std::array<u32, 3> indices{ 0, 1, 2 };
    vao->SetIndexBuffer(IndexBuffer::Create(indices.data(), 3));

    const std::array<glm::vec4, 2> zeros{};
    auto ubo = UniformBuffer::Create(sizeof(zeros), 18);
    ubo->SetData(zeros.data(), sizeof(zeros));
    auto ssbo = StorageBuffer::Create(sizeof(zeros), 15);
    ssbo->SetData(zeros.data(), sizeof(zeros));
    FramebufferSpecification spec;
    spec.Width = kSize;
    spec.Height = kSize;
    spec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::Depth };
    auto framebuffer = Framebuffer::Create(spec);
    ASSERT_TRUE(framebuffer);

    SubmitFrame([&]()
                {
                    framebuffer->Bind();
                    RenderCommand::SetViewport(0, 0, kSize, kSize);
                    RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
                    RenderCommand::Clear();
                    RenderCommand::SetDepthTest(false);
                    RenderCommand::SetBlendState(false);
                    RenderCommand::DisableCulling();
                    shader->Bind();
                    vao->Bind();
                    ubo->Bind();
                    ssbo->Bind();
                    vb->SetData({ left, sizeof(left) });
                    RenderCommand::DrawIndexed(vao, 3);
                    vb->SetData({ right, sizeof(right) });
                    RenderCommand::DrawIndexed(vao, 3);

                    RHI::Barrier toSampled{};
                    toSampled.Resource = framebuffer->GetColorAttachmentHandle(0);
                    toSampled.Before = RHI::Access::ColorAttachmentWrite;
                    toSampled.After = RHI::Access::ShaderSampleRead;
                    api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 }); });

    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 2u);
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);
    TArray64<u8> pixels;
    auto* vkFramebuffer = static_cast<VulkanFramebuffer*>(framebuffer.Raw());
    ASSERT_TRUE(vkFramebuffer->GetColorAttachmentImage(0)->GetData(pixels, 0));
    ASSERT_EQ(pixels.Num(), static_cast<sizet>(kSize) * kSize * 4);
    const auto redAt = [&](u32 x)
    { return pixels[(64u * kSize + x) * 4u]; };
    const auto greenAt = [&](u32 x)
    { return pixels[(64u * kSize + x) * 4u + 1u]; };
    EXPECT_NEAR(redAt(32), 153, 3);
    EXPECT_NEAR(greenAt(96), 179, 3);
    EXPECT_EQ(redAt(96), 0);
    EXPECT_EQ(greenAt(32), 0);

    // Leave room for the uniform but force the vertex snapshot and root
    // struct past the end of the fixed slot. Both must still reach the GPU.
    auto& arena = VulkanFrameArena::Get();
    arena.BeginFrame(0);
    const u64 failures = arena.GetOverflowCount();
    ASSERT_TRUE(arena.Allocate(arena.GetSlotCapacityBytes() - 320u).IsValid());
    SubmitFrame([&]()
                {
                    framebuffer->Bind();
                    RenderCommand::SetViewport(0, 0, kSize, kSize);
                    RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
                    RenderCommand::Clear();
                    RenderCommand::SetDepthTest(false);
                    RenderCommand::SetBlendState(false);
                    RenderCommand::DisableCulling();
                    shader->Bind();
                    vao->Bind();
                    ubo->Bind();
                    ssbo->Bind();
                    vb->SetData({ left, sizeof(left) });
                    RenderCommand::DrawIndexed(vao, 3);
                    RHI::Barrier toSampled{};
                    toSampled.Resource = framebuffer->GetColorAttachmentHandle(0);
                    toSampled.Before = RHI::Access::ColorAttachmentWrite;
                    toSampled.After = RHI::Access::ShaderSampleRead;
                    api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 }); });
    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 1u);
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);
    EXPECT_EQ(arena.GetOverflowCount(), failures);
    EXPECT_GT(arena.GetConsumerBytesThisFrame(VulkanFrameArenaConsumer::UniformSnapshot), 0u);
    EXPECT_EQ(arena.GetConsumerBytesThisFrame(VulkanFrameArenaConsumer::VertexSnapshot), sizeof(left));
    ASSERT_TRUE(vkFramebuffer->GetColorAttachmentImage(0)->GetData(pixels, 0));
    ASSERT_EQ(pixels.Num(), static_cast<sizet>(kSize) * kSize * 4);
    EXPECT_NEAR(redAt(32), 153, 3);
    EXPECT_EQ(greenAt(96), 0);
}

// #1446. A bound groom rewrites a 125-219 MB vertex stream every frame. Since
// #1433 every rewrite became a whole-range arena snapshot, and a 16 MiB slot can
// never hold one, so each of the coat's draws was dropped and every animated
// animal rendered bald on Vulkan. A stream whose writes outgrow half a slot is
// now written by copies recorded in command order instead. The contract is
// unchanged and asserted the same way as the test above: two writes, a draw
// after each, BOTH draws land with their own bytes, nothing is dropped.
TEST_F(VulkanPassSuite, VertexStreamLargerThanTheArenaKeepsCommandOrderWithoutDroppingDraws)
{
    constexpr u32 kSize = 128;
    auto& arena = VulkanFrameArena::Get();
    arena.BeginFrame(0);
    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    auto shader = Shader::Create("assets/shaders/tests/UploadOrderingProbe.glsl");
    ASSERT_TRUE(shader);
    ASSERT_EQ(shader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    struct Vertex
    {
        f32 X, Y, R, G;
    };
    const Vertex left[] = { { -0.9f, -0.8f, 0.6f, 0.0f },
                            { -0.1f, -0.8f, 0.6f, 0.0f },
                            { -0.5f, 0.8f, 0.6f, 0.0f } };
    const Vertex right[] = { { 0.1f, -0.8f, 0.0f, 0.7f },
                             { 0.9f, -0.8f, 0.0f, 0.7f },
                             { 0.5f, 0.8f, 0.0f, 0.7f } };

    // A whole slot plus a page: one snapshot of this could never fit, which is
    // the groom's case exactly (it writes the whole buffer every frame).
    const u32 streamBytes = static_cast<u32>(arena.GetSlotCapacityBytes() + 4096u);
    ASSERT_GT(streamBytes, VulkanVertexBuffer::CommandOrderedThresholdBytes());
    std::vector<u8> leftPayload(streamBytes, 0u);
    std::vector<u8> rightPayload(streamBytes, 0u);
    std::memcpy(leftPayload.data(), left, sizeof(left));
    std::memcpy(rightPayload.data(), right, sizeof(right));

    auto vao = VertexArray::Create();
    auto vb = VertexBuffer::Create(streamBytes);
    vb->SetLayout({ { ShaderDataType::Float2, "a_Position" }, { ShaderDataType::Float2, "a_Colour" } });
    vao->AddVertexBuffer(vb);
    std::array<u32, 3> indices{ 0, 1, 2 };
    vao->SetIndexBuffer(IndexBuffer::Create(indices.data(), 3));

    const std::array<glm::vec4, 2> zeros{};
    auto ubo = UniformBuffer::Create(sizeof(zeros), 18);
    ubo->SetData(zeros.data(), sizeof(zeros));
    auto ssbo = StorageBuffer::Create(sizeof(zeros), 15);
    ssbo->SetData(zeros.data(), sizeof(zeros));
    FramebufferSpecification spec;
    spec.Width = kSize;
    spec.Height = kSize;
    spec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::Depth };
    auto framebuffer = Framebuffer::Create(spec);
    ASSERT_TRUE(framebuffer);

    const u64 overflowsBefore = arena.GetOverflowCount();
    u64 vertexSnapshotBytes = 0;
    SubmitFrame([&]()
                {
                    framebuffer->Bind();
                    RenderCommand::SetViewport(0, 0, kSize, kSize);
                    RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
                    RenderCommand::Clear();
                    RenderCommand::SetDepthTest(false);
                    RenderCommand::SetBlendState(false);
                    RenderCommand::DisableCulling();
                    shader->Bind();
                    vao->Bind();
                    ubo->Bind();
                    ssbo->Bind();
                    vb->SetData({ leftPayload.data(), streamBytes });
                    RenderCommand::DrawIndexed(vao, 3);
                    vb->SetData({ rightPayload.data(), streamBytes });
                    RenderCommand::DrawIndexed(vao, 3);
                    vertexSnapshotBytes = arena.GetConsumerBytesThisFrame(VulkanFrameArenaConsumer::VertexSnapshot);

                    RHI::Barrier toSampled{};
                    toSampled.Resource = framebuffer->GetColorAttachmentHandle(0);
                    toSampled.Before = RHI::Access::ColorAttachmentWrite;
                    toSampled.After = RHI::Access::ShaderSampleRead;
                    api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 }); });

    EXPECT_TRUE(static_cast<VulkanVertexBuffer*>(vb.Raw())->IsCommandOrdered());
    EXPECT_EQ(vertexSnapshotBytes, 0u) << "a stream this large must not touch the frame arena at all";
    EXPECT_EQ(arena.GetOverflowCount(), overflowsBefore);
    EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 2u);
    EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u) << "the #1446 symptom: the coat's draw was dropped";
    TArray64<u8> pixels;
    auto* vkFramebuffer = static_cast<VulkanFramebuffer*>(framebuffer.Raw());
    ASSERT_TRUE(vkFramebuffer->GetColorAttachmentImage(0)->GetData(pixels, 0));
    ASSERT_EQ(pixels.Num(), static_cast<sizet>(kSize) * kSize * 4);
    const auto redAt = [&](u32 x)
    { return pixels[(64u * kSize + x) * 4u]; };
    const auto greenAt = [&](u32 x)
    { return pixels[(64u * kSize + x) * 4u + 1u]; };
    // Command order: the first draw read the FIRST write, though the second
    // write reached the same persistent allocation before the frame submitted.
    EXPECT_NEAR(redAt(32), 153, 3) << "the first draw must see the first write";
    EXPECT_NEAR(greenAt(96), 179, 3) << "the second draw must see the second write";
    EXPECT_EQ(redAt(96), 0);
    EXPECT_EQ(greenAt(32), 0);

    // The small side of the threshold is untouched: a stream written in small
    // pieces keeps its arena snapshot (particles, precipitation).
    auto small = VertexBuffer::Create(sizeof(left));
    small->SetData({ left, sizeof(left) });
    small->SetData({ right, sizeof(right) });
    EXPECT_FALSE(static_cast<VulkanVertexBuffer*>(small.Raw())->IsCommandOrdered());
}

TEST_F(VulkanPassSuite, PartialUniformAndStorageRewritesPreserveBothDrawsAndTheUntouchedPrefix)
{
    constexpr u32 kSize = 128;
    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    auto shader = Shader::Create("assets/shaders/tests/UploadOrderingProbe.glsl");
    ASSERT_TRUE(shader);
    ASSERT_EQ(shader->GetCompilationStatus(), ShaderCompilationStatus::Ready);

    struct Vertex
    {
        f32 X, Y, R, G;
    };
    const Vertex left[] = { { -0.9f, -0.8f, 0.0f, 0.0f },
                            { -0.1f, -0.8f, 0.0f, 0.0f },
                            { -0.5f, 0.8f, 0.0f, 0.0f } };
    const Vertex right[] = { { 0.1f, -0.8f, 0.0f, 0.0f },
                             { 0.9f, -0.8f, 0.0f, 0.0f },
                             { 0.5f, 0.8f, 0.0f, 0.0f } };
    std::array<u32, 3> indices{ 0, 1, 2 };
    const auto makeVao = [&](const Vertex* vertices)
    {
        auto vao = VertexArray::Create();
        auto vb = VertexBuffer::Create(vertices, sizeof(left));
        vb->SetLayout({ { ShaderDataType::Float2, "a_Position" }, { ShaderDataType::Float2, "a_Colour" } });
        vao->AddVertexBuffer(vb);
        vao->SetIndexBuffer(IndexBuffer::Create(indices.data(), 3));
        return vao;
    };
    auto leftVao = makeVao(left);
    auto rightVao = makeVao(right);
    const std::array<glm::vec4, 2> zero{};
    auto ubo = UniformBuffer::Create(sizeof(zero), 18);
    auto ssbo = StorageBuffer::Create(sizeof(zero), 15);
    FramebufferSpecification spec;
    spec.Width = kSize;
    spec.Height = kSize;
    spec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::Depth };
    auto framebuffer = Framebuffer::Create(spec);
    ASSERT_TRUE(framebuffer);

    for (const bool exerciseUniform : { true, false })
    {
        VulkanFrameArena::Get().BeginFrame(0);
        ubo->SetData(zero.data(), sizeof(zero));
        ssbo->SetData(zero.data(), sizeof(zero));
        const glm::vec4 first(0.6f, 0.0f, 0.0f, 0.0f);
        const glm::vec4 second(0.7f, 0.0f, 0.0f, 0.0f);
        SubmitFrame([&]()
                    {
                        framebuffer->Bind();
                        RenderCommand::SetViewport(0, 0, kSize, kSize);
                        RenderCommand::SetClearColor({ 0.0f, 0.0f, 0.0f, 1.0f });
                        RenderCommand::Clear();
                        RenderCommand::SetDepthTest(false);
                        RenderCommand::SetBlendState(false);
                        RenderCommand::DisableCulling();
                        shader->Bind();
                        ubo->Bind();
                        ssbo->Bind();
                        if (exerciseUniform)
                            ubo->SetData(&first, sizeof(first));
                        else
                            ssbo->SetData(&first, sizeof(first));
                        leftVao->Bind();
                        RenderCommand::DrawIndexed(leftVao, 3);
                        if (exerciseUniform)
                            ubo->SetData(&second, sizeof(second), sizeof(glm::vec4));
                        else
                            ssbo->SetData(&second, sizeof(second), sizeof(glm::vec4));
                        rightVao->Bind();
                        RenderCommand::DrawIndexed(rightVao, 3);

                        RHI::Barrier toSampled{};
                        toSampled.Resource = framebuffer->GetColorAttachmentHandle(0);
                        toSampled.Before = RHI::Access::ColorAttachmentWrite;
                        toSampled.After = RHI::Access::ShaderSampleRead;
                        api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toSampled, 1 }); });

        EXPECT_EQ(api.GetPreparedDrawsThisRecording(), 2u);
        EXPECT_EQ(api.GetDroppedDrawsThisRecording(), 0u);
        TArray64<u8> pixels;
        auto* vkFramebuffer = static_cast<VulkanFramebuffer*>(framebuffer.Raw());
        ASSERT_TRUE(vkFramebuffer->GetColorAttachmentImage(0)->GetData(pixels, 0));
        ASSERT_EQ(pixels.Num(), static_cast<sizet>(kSize) * kSize * 4);
        const auto channelAt = [&](u32 x, u32 channel)
        { return pixels[(64u * kSize + x) * 4u + channel]; };
        EXPECT_NEAR(channelAt(32, 0), 153, 3) << "the first draw must keep its original prefix";
        EXPECT_EQ(channelAt(32, 1), 0) << "the first draw must keep its untouched tail";
        EXPECT_NEAR(channelAt(96, 0), 153, 3) << "the second draw must retain bytes outside the partial write";
        EXPECT_NEAR(channelAt(96, 1), 179, 3) << "the partial write must reach the second draw";
    }
}

TEST_F(VulkanPassSuite, ZeroSizedStorageBufferSnapshotStagesClampedBackingWithoutNullWrite)
{
    VulkanFrameArena::Get().BeginFrame(0);
    auto ssbo = StorageBuffer::Create(0, StorageBuffer::kNoBinding, StorageBufferUsage::DynamicDraw);
    ASSERT_TRUE(ssbo);
    auto* vkSsbo = static_cast<VulkanStorageBuffer*>(ssbo.Raw());
    const u64 refusedBefore = VulkanStorageBuffer::GetSnapshotRefusedCount();

    VkDeviceAddress firstSnapshot = 0;
    VkDeviceAddress secondSnapshot = 0;
    const u8 firstByte = 0x5Au;
    const u8 secondByte = 0xA5u;
    SubmitFrame([&]()
                {
                    ssbo->SetData(&firstByte, 1u, 0u);
                    EXPECT_EQ(vkSsbo->GetLiveSnapshotBytes(), 1u);
                    ASSERT_NE(vkSsbo->GetLiveSnapshotCpuData(), nullptr);
                    EXPECT_EQ(*static_cast<const u8*>(vkSsbo->GetLiveSnapshotCpuData()), firstByte);
                    firstSnapshot = vkSsbo->GetRootDataAddress();

                    // After consumption by a draw (GetRootDataAddress), a second 1-byte
                    // write stages a distinct 1-byte arena snapshot rather than calling
                    // Allocate(0) -> nullptr.
                    ssbo->SetData(&secondByte, 1u, 0u);
                    EXPECT_EQ(vkSsbo->GetLiveSnapshotBytes(), 1u);
                    ASSERT_NE(vkSsbo->GetLiveSnapshotCpuData(), nullptr);
                    EXPECT_EQ(*static_cast<const u8*>(vkSsbo->GetLiveSnapshotCpuData()), secondByte);
                    secondSnapshot = vkSsbo->GetRootDataAddress(); });

    EXPECT_NE(firstSnapshot, 0u);
    EXPECT_NE(secondSnapshot, 0u);
    EXPECT_NE(firstSnapshot, secondSnapshot);
    EXPECT_NE(firstSnapshot, vkSsbo->GetDeviceAddress());
    EXPECT_NE(secondSnapshot, vkSsbo->GetDeviceAddress());
    EXPECT_EQ(VulkanStorageBuffer::GetSnapshotRefusedCount(), refusedBefore);
}

namespace
{
    // Levers::FaultVulkanStagingReuse for one arm of a delayed-read test, restored
    // whatever the arm does (#1543's negative control): an assertion that ends
    // the arm early must not leave every later test on the in-place reuse path.
    struct ScopedStagingReuseFault
    {
        explicit ScopedStagingReuseFault(bool on)
            : m_Previous(Levers::FaultVulkanStagingReuse())
        {
            Levers::SetFaultVulkanStagingReuse(on);
        }
        ~ScopedStagingReuseFault()
        {
            Levers::SetFaultVulkanStagingReuse(m_Previous);
        }
        ScopedStagingReuseFault(const ScopedStagingReuseFault&) = delete;
        ScopedStagingReuseFault& operator=(const ScopedStagingReuseFault&) = delete;
        ScopedStagingReuseFault(ScopedStagingReuseFault&&) = delete;
        ScopedStagingReuseFault& operator=(ScopedStagingReuseFault&&) = delete;

      private:
        bool m_Previous;
    };
} // namespace

TEST_F(VulkanPassSuite, InterleavedParticleEmitUploadsKeepDistinctComputeInputs)
{
    GPUParticle first{};
    first.PositionLifetime = glm::vec4(0.25f, 0.0f, 0.0f, 1.0f);
    GPUParticle second{};
    second.PositionLifetime = glm::vec4(0.75f, 0.0f, 0.0f, 1.0f);
    // Two batches recorded into one frame; what the two dispatches emitted.
    const auto emitTwo = [&](bool fault, std::array<GPUParticle, 8>& actual)
    {
        GPUParticleSystem particles(8);
        {
            const ScopedStagingReuseFault reuse(fault);
            ASSERT_TRUE(particles.IsInitialized());
            ASSERT_TRUE(particles.GetShaderHealth().Emit);
            VulkanFrameArena::Get().BeginFrame(0);
            SubmitFrame([&]()
                        {
                            particles.EmitParticles(std::span<const GPUParticle>(&first, 1));
                            particles.EmitParticles(std::span<const GPUParticle>(&second, 1)); });
        }
        particles.GetParticleSSBO()->GetData(actual.data(), sizeof(actual));
    };

    std::array<GPUParticle, 8> actual{};
    ASSERT_NO_FATAL_FAILURE(emitTwo(false, actual));
    EXPECT_NEAR(actual[7].PositionLifetime.x, 0.25f, 1e-6f)
        << "the first dispatch must read its own staging range";
    EXPECT_NEAR(actual[6].PositionLifetime.x, 0.75f, 1e-6f)
        << "the second dispatch must read the second upload";
    EXPECT_NEAR(actual[7].Misc.z, 1.0f, 1e-6f);
    EXPECT_NEAR(actual[6].Misc.z, 1.0f, 1e-6f);

    // NEGATIVE CONTROL (#1543): one buffer rewritten in place hands BOTH
    // dispatches the second batch, which this test must be able to see.
    std::array<GPUParticle, 8> reused{};
    ASSERT_NO_FATAL_FAILURE(emitTwo(true, reused));
    EXPECT_NEAR(reused[7].PositionLifetime.x, 0.75f, 1e-6f)
        << "in-place reuse did not reach the first dispatch, so the check above cannot see the race";
}

// =============================================================================
// Delayed-frame reads of per-version buffers (issue #1526, item 4).
//
// Every new version of a buffer a compute or acceleration-structure consumer
// reads goes to NEW memory instead of being rewritten in place
// (docs/agent-rules/vulkan-command-ordered-buffer-writes.md, "Current
// buffer-family audit"): the foliage cull input, the skeletal palette and the
// groom proxy publish a fresh allocation and retire the old one through
// VulkanDeferredReclaim; the per-dispatch staging families (fluid emit and
// body proxies, particle emit) take a frame-arena range (#1543). Each test
// holds a read of the OLD version on the async compute queue behind an
// unsignalled timeline semaphore — a consumer from an earlier frame that has
// not executed yet — publishes the next version through the production call,
// then releases the read and requires the OLD bytes. In-place reuse
// overwrites them before the read executes, so each test fails when its
// producer is reverted to rewriting one buffer (the negative controls in the
// PR bodies name the revert for each).
//
// At most ONE SubmitFrame may run between the publish and the release: the
// reclaim destroys an entry after two completed frames, which is the
// production frames-in-flight contract the old version relies on.
// =============================================================================
namespace
{
    // `Immediate` reads now on the GRAPHICS queue: a second read on the compute
    // queue could wait behind a held one on a driver that runs a queue in order.
    enum class ReadTiming : u8
    {
        Held,
        Immediate,
    };

    class DelayedComputeRead
    {
      public:
        DelayedComputeRead(VulkanDevice& device, VkBuffer source, VkDeviceSize offset, VkDeviceSize bytes,
                           ReadTiming timing = ReadTiming::Held)
            : m_Device(device.GetDevice()), m_Bytes(bytes)
        {
            const bool held = timing == ReadTiming::Held;
            VkBufferCreateInfo bufferInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
            bufferInfo.size = bytes;
            bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            if (vkCreateBuffer(m_Device, &bufferInfo, nullptr, &m_Readback) != VK_SUCCESS)
                return;
            VkMemoryRequirements requirements{};
            vkGetBufferMemoryRequirements(m_Device, m_Readback, &requirements);
            VkPhysicalDeviceMemoryProperties properties{};
            vkGetPhysicalDeviceMemoryProperties(device.GetPhysicalDevice(), &properties);
            constexpr VkMemoryPropertyFlags kWanted =
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            u32 memoryType = UINT32_MAX;
            for (u32 i = 0; i < properties.memoryTypeCount; ++i)
            {
                if ((requirements.memoryTypeBits & (1u << i)) != 0u &&
                    (properties.memoryTypes[i].propertyFlags & kWanted) == kWanted)
                {
                    memoryType = i;
                    break;
                }
            }
            if (memoryType == UINT32_MAX)
                return;
            VkMemoryAllocateInfo allocInfo{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            allocInfo.allocationSize = requirements.size;
            allocInfo.memoryTypeIndex = memoryType;
            if (vkAllocateMemory(m_Device, &allocInfo, nullptr, &m_Memory) != VK_SUCCESS ||
                vkBindBufferMemory(m_Device, m_Readback, m_Memory, 0) != VK_SUCCESS)
                return;

            VkCommandPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
            poolInfo.queueFamilyIndex = held ? device.GetAsyncComputeQueueFamily() : device.GetQueueFamily();
            if (vkCreateCommandPool(m_Device, &poolInfo, nullptr, &m_Pool) != VK_SUCCESS)
                return;
            VkCommandBufferAllocateInfo cmdInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
            cmdInfo.commandPool = m_Pool;
            cmdInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            cmdInfo.commandBufferCount = 1;
            VkCommandBuffer cmd = VK_NULL_HANDLE;
            if (vkAllocateCommandBuffers(m_Device, &cmdInfo, &cmd) != VK_SUCCESS)
                return;
            VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
            vkBeginCommandBuffer(cmd, &begin);
            const VkBufferCopy copy{ offset, 0, bytes };
            vkCmdCopyBuffer(cmd, source, m_Readback, 1, &copy);
            // The fence wait alone does not make the copy's writes visible to
            // the host: a transfer-write -> host-read dependency does.
            VkMemoryBarrier2 toHost{ VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
            toHost.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
            toHost.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            toHost.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
            toHost.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
            VkDependencyInfo hostDependency{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
            hostDependency.memoryBarrierCount = 1;
            hostDependency.pMemoryBarriers = &toHost;
            vkCmdPipelineBarrier2(cmd, &hostDependency);
            if (vkEndCommandBuffer(cmd) != VK_SUCCESS)
                return;

            VkSemaphoreTypeCreateInfo type{ VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
            type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
            VkSemaphoreCreateInfo semaphoreInfo{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
            semaphoreInfo.pNext = &type;
            VkFenceCreateInfo fenceInfo{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
            if (vkCreateSemaphore(m_Device, &semaphoreInfo, nullptr, &m_Gate) != VK_SUCCESS ||
                vkCreateFence(m_Device, &fenceInfo, nullptr, &m_Fence) != VK_SUCCESS)
                return;
            const u64 waitValue = 1;
            VkTimelineSemaphoreSubmitInfo timeline{ VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
            timeline.waitSemaphoreValueCount = 1;
            timeline.pWaitSemaphoreValues = &waitValue;
            const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
            VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
            if (held)
            {
                submit.pNext = &timeline;
                submit.waitSemaphoreCount = 1;
                submit.pWaitSemaphores = &m_Gate;
                submit.pWaitDstStageMask = &waitStage;
            }
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &cmd;
            m_Pending = vkQueueSubmit(held ? device.GetAsyncComputeQueue() : device.GetQueue(), 1, &submit, m_Fence) ==
                        VK_SUCCESS;
        }

        ~DelayedComputeRead()
        {
            if (m_Pending)
                (void)Release();
            if (m_Fence != VK_NULL_HANDLE)
                vkDestroyFence(m_Device, m_Fence, nullptr);
            if (m_Gate != VK_NULL_HANDLE)
                vkDestroySemaphore(m_Device, m_Gate, nullptr);
            if (m_Pool != VK_NULL_HANDLE)
                vkDestroyCommandPool(m_Device, m_Pool, nullptr);
            if (m_Readback != VK_NULL_HANDLE)
                vkDestroyBuffer(m_Device, m_Readback, nullptr);
            if (m_Memory != VK_NULL_HANDLE)
                vkFreeMemory(m_Device, m_Memory, nullptr);
        }
        DelayedComputeRead(const DelayedComputeRead&) = delete;
        DelayedComputeRead& operator=(const DelayedComputeRead&) = delete;

        [[nodiscard]] bool IsPending() const
        {
            return m_Pending;
        }

        // Let the held read execute, wait for it, and return what it read.
        [[nodiscard]] std::vector<u8> Release()
        {
            std::vector<u8> bytes;
            if (!m_Pending)
                return bytes;
            VkSemaphoreSignalInfo signal{ VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO };
            signal.semaphore = m_Gate;
            signal.value = 1;
            vkSignalSemaphore(m_Device, &signal);
            vkWaitForFences(m_Device, 1, &m_Fence, VK_TRUE, UINT64_MAX);
            m_Pending = false;
            void* mapped = nullptr;
            if (vkMapMemory(m_Device, m_Memory, 0, m_Bytes, 0, &mapped) == VK_SUCCESS)
            {
                bytes.resize(static_cast<sizet>(m_Bytes));
                std::memcpy(bytes.data(), mapped, bytes.size());
                vkUnmapMemory(m_Device, m_Memory);
            }
            return bytes;
        }

      private:
        VkDevice m_Device = VK_NULL_HANDLE;
        VkDeviceSize m_Bytes = 0;
        VkBuffer m_Readback = VK_NULL_HANDLE;
        VkDeviceMemory m_Memory = VK_NULL_HANDLE;
        VkCommandPool m_Pool = VK_NULL_HANDLE;
        VkSemaphore m_Gate = VK_NULL_HANDLE;
        VkFence m_Fence = VK_NULL_HANDLE;
        bool m_Pending = false;
    };

    // Where a binding's bytes live now: its object's buffer, or the frame-arena
    // range RenderCommand::BindTransientStorage published there (#1543).
    struct BoundRange
    {
        VkBuffer Buffer = VK_NULL_HANDLE;
        VkDeviceSize Offset = 0;
    };
    [[nodiscard]] BoundRange BoundStorageRange(u32 binding)
    {
        if (const auto* buffer = VulkanBindingState::Get().GetStorageBuffer(binding))
            return { buffer->GetVkBuffer(), buffer->GetBufferOffset() };
        BoundRange range;
        u64 offset = 0;
        if (VulkanFrameArena::Get().ResolveAddress(VulkanBindingState::Get().GetStorageBufferAddress(binding),
                                                   range.Buffer, offset))
            range.Offset = offset;
        return range;
    }

    // The foliage registry driver loop from FoliageRenderer::GenerateInstances
    // (the same shape FoliageInstanceIdentityPropertyTests keeps), returning
    // layer 0's instance count.
    [[nodiscard]] u32 RegenerateFlatFoliage(FoliageInstanceRegistry& registry, const TArray<FoliageLayer>& layers,
                                            f32 height)
    {
        constexpr u32 kResolution = 32;
        constexpr f32 kWorldSize = 32.0f;
        const TArray<f32> heights(static_cast<sizet>(kResolution) * kResolution, height);
        registry.BeginGeneration(layers);
        TArray<FoliagePlacement::Placement> placements;
        FoliagePlacement::GenerateLayer(layers[0], 0u, heights, kResolution, nullptr, kWorldSize, kWorldSize, 20.0f,
                                        placements);
        registry.BeginLayer(0u, layers[0], FoliagePlacement::SeedForLayer(0u),
                            FoliagePlacement::SpacingForDensity(layers[0].Density), kWorldSize, kWorldSize,
                            FoliageRepresentation::MeshCard, false);
        for (u32 row = 0; row < static_cast<u32>(placements.Num()); ++row)
            registry.AddInstance(placements[row].m_CellX, placements[row].m_CellZ, placements[row].m_Row, row);
        registry.EndLayer();
        registry.EndGeneration();
        return static_cast<u32>(placements.Num());
    }
} // namespace

// The foliage GPU cull's layer input: a same-sized regeneration must not
// rewrite the buffer an earlier frame's cull dispatch is still reading.
TEST_F(VulkanPassSuite, FoliageCullLayerInputSurvivesADelayedRead)
{
    if (!m_Device->HasAsyncComputeQueue())
        GTEST_SKIP() << "A separate compute queue is needed to hold the old read.";

    TArray<FoliageLayer> layers;
    FoliageLayer layer;
    layer.Name = "delayed-read";
    layer.Density = 0.25f;
    layers.Add(layer);
    FoliageInstanceRegistry registry;
    const u32 instanceCount = RegenerateFlatFoliage(registry, layers, 0.5f);
    ASSERT_GT(instanceCount, 0u);

    FoliageGPUCuller culler;
    FoliageGPUCuller::LayerResources resources;
    FoliageBoundsProfile first;
    first.m_MaxY = 1.0f;
    ASSERT_TRUE(culler.BuildLayer(resources, registry, 0u, instanceCount, first));
    const auto oldBuffer = ResolveVulkanBufferView(resources.LayerBuffer->GetRHIHandle());
    const u32 oldSize = resources.LayerBuffer->GetSize();

    DelayedComputeRead read(*m_Device, oldBuffer.Buffer, oldBuffer.Offset, sizeof(FoliageCullLayerHeader));
    ASSERT_TRUE(read.IsPending());

    // The next generation: the same plants on raised ground, so the registry
    // advances its generation (a same-field regeneration does not, and
    // BuildLayer would return early), the byte count stays, and the header and
    // group bounds change.
    const u64 generation = registry.GetGeneration();
    ASSERT_EQ(RegenerateFlatFoliage(registry, layers, 0.6f), instanceCount);
    ASSERT_NE(registry.GetGeneration(), generation) << "the fixture must produce a NEW generation";
    FoliageBoundsProfile second = first;
    second.m_MaxY = 2.0f;
    ASSERT_TRUE(culler.BuildLayer(resources, registry, 0u, instanceCount, second));
    EXPECT_EQ(resources.LayerBuffer->GetSize(), oldSize) << "the fixture must exercise the SAME-size branch";
    {
        // The next version really carries the new header, so the check below
        // cannot pass because nothing was rewritten.
        DelayedComputeRead current(*m_Device,
                                   static_cast<VulkanStorageBuffer*>(resources.LayerBuffer.Raw())->GetVkBuffer(),
                                   static_cast<VulkanStorageBuffer*>(resources.LayerBuffer.Raw())->GetBufferOffset(),
                                   sizeof(FoliageCullLayerHeader), ReadTiming::Immediate);
        const std::vector<u8> now = current.Release();
        ASSERT_EQ(now.size(), sizeof(FoliageCullLayerHeader));
        FoliageCullLayerHeader published{};
        std::memcpy(&published, now.data(), sizeof(published));
        ASSERT_FLOAT_EQ(published.MaxY, 2.0f) << "BuildLayer did not publish the next generation";
    }
    SubmitFrame([]() {});

    const std::vector<u8> bytes = read.Release();
    ASSERT_EQ(bytes.size(), sizeof(FoliageCullLayerHeader));
    FoliageCullLayerHeader header{};
    std::memcpy(&header, bytes.data(), sizeof(header));
    EXPECT_FLOAT_EQ(header.MaxY, 1.0f) << "the delayed cull read the NEXT generation's layer input";
    EXPECT_EQ(header.InstanceCount, instanceCount);
}

// GPU fluid emit staging: an earlier frame's emit dispatch keeps its batch. The
// fault arm rewrites one buffer in place, and must be seen doing so.
TEST_F(VulkanPassSuite, FluidEmitStagingSurvivesADelayedRead)
{
    if (!m_Device->HasAsyncComputeQueue())
        GTEST_SKIP() << "A separate compute queue is needed to hold the old read.";
    const GPUFluidEmitEntry first{ .Position = { -0.5f, 0.0f, 0.0f, 0.0f }, .Velocity = { 0.0f, 0.0f, 0.0f, 0.0f } };
    const GPUFluidEmitEntry second{ .Position = { 0.5f, 0.0f, 0.0f, 0.0f }, .Velocity = { 0.0f, 0.0f, 0.0f, 0.0f } };
    // What the held read of the first batch saw once the second was published.
    const auto delayedRead = [&](bool fault, f32& seenX)
    {
        const ScopedStagingReuseFault reuse(fault);
        GPUFluidSolver solver(16);
        ASSERT_TRUE(solver.IsValid());
        FluidSolverParams params;
        params.BoundsMin = { -1.0f, -1.0f, -1.0f };
        params.BoundsMax = { 1.0f, 1.0f, 1.0f };
        params.SolverIterations = 1;

        BoundRange old;
        SubmitFrame([&]()
                    {
                        solver.Emit(std::span(&first, 1));
                        solver.Step(params, 1.0f / 60.0f, {}, {});
                        old = BoundStorageRange(ShaderBindingLayout::SSBO_FLUID_EMIT_STAGING); });
        ASSERT_NE(old.Buffer, VK_NULL_HANDLE);

        DelayedComputeRead read(*m_Device, old.Buffer, old.Offset, sizeof(GPUFluidEmitEntry));
        ASSERT_TRUE(read.IsPending());
        BoundRange next;
        SubmitFrame([&]()
                    {
                        solver.Emit(std::span(&second, 1));
                        solver.Step(params, 1.0f / 60.0f, {}, {});
                        next = BoundStorageRange(ShaderBindingLayout::SSBO_FLUID_EMIT_STAGING); });
        ASSERT_NE(next.Buffer, VK_NULL_HANDLE);
        {
            // The second batch really was published, so the check below cannot
            // pass because nothing was rewritten.
            DelayedComputeRead current(*m_Device, next.Buffer, next.Offset, sizeof(GPUFluidEmitEntry),
                                       ReadTiming::Immediate);
            const std::vector<u8> now = current.Release();
            ASSERT_EQ(now.size(), sizeof(GPUFluidEmitEntry));
            GPUFluidEmitEntry published{};
            std::memcpy(&published, now.data(), sizeof(published));
            ASSERT_FLOAT_EQ(published.Position.x, 0.5f) << "the step did not publish the second batch";
        }

        const std::vector<u8> bytes = read.Release();
        ASSERT_EQ(bytes.size(), sizeof(GPUFluidEmitEntry));
        GPUFluidEmitEntry seen{};
        std::memcpy(&seen, bytes.data(), sizeof(seen));
        seenX = seen.Position.x;
        EXPECT_EQ(solver.RefreshExactCount(), 2u);
    };
    f32 shipped = 0.0f;
    ASSERT_NO_FATAL_FAILURE(delayedRead(false, shipped));
    EXPECT_FLOAT_EQ(shipped, -0.5f) << "the delayed emit read the NEXT batch";
    f32 faulted = 0.0f;
    ASSERT_NO_FATAL_FAILURE(delayedRead(true, faulted));
    EXPECT_FLOAT_EQ(faulted, 0.5f) << "NEGATIVE CONTROL: in-place reuse did not reach the held read, so the test "
                                      "cannot see the race it exists for";
}

// GPU fluid body proxies: an earlier step's collision read keeps its proxies.
TEST_F(VulkanPassSuite, FluidBodyProxiesSurviveADelayedRead)
{
    if (!m_Device->HasAsyncComputeQueue())
        GTEST_SKIP() << "A separate compute queue is needed to hold the old read.";
    const GPUFluidEmitEntry particle{ .Position = { 0.0f, 0.0f, 0.0f, 0.0f }, .Velocity = { 0.0f, 0.0f, 0.0f, 0.0f } };
    const auto delayedRead = [&](bool fault, f32& seenX)
    {
        const ScopedStagingReuseFault reuse(fault);
        GPUFluidSolver solver(16);
        ASSERT_TRUE(solver.IsValid());
        FluidSolverParams params;
        params.BoundsMin = { -1.0f, -1.0f, -1.0f };
        params.BoundsMax = { 1.0f, 1.0f, 1.0f };
        params.SolverIterations = 1;

        FluidBodyProxy proxy{};
        proxy.Position = { 0.8f, 0.8f, 0.8f, static_cast<f32>(FluidBodyProxyShape::Sphere) };
        proxy.Rotation = { 0.0f, 0.0f, 0.0f, 1.0f };
        proxy.HalfExtents = { 0.1f, 0.0f, 0.0f, 0.0f };
        BoundRange old;
        SubmitFrame([&]()
                    {
                        solver.Emit(std::span(&particle, 1));
                        solver.Step(params, 1.0f / 60.0f, std::span(&proxy, 1), {});
                        old = BoundStorageRange(ShaderBindingLayout::SSBO_FLUID_BODY_PROXIES); });
        ASSERT_NE(old.Buffer, VK_NULL_HANDLE);

        DelayedComputeRead read(*m_Device, old.Buffer, old.Offset, sizeof(FluidBodyProxy));
        ASSERT_TRUE(read.IsPending());
        // The same proxy count, so a reused buffer would take the write.
        proxy.Position.x = -0.8f;
        BoundRange next;
        SubmitFrame([&]()
                    {
                        solver.Step(params, 1.0f / 60.0f, std::span(&proxy, 1), {});
                        next = BoundStorageRange(ShaderBindingLayout::SSBO_FLUID_BODY_PROXIES); });
        ASSERT_NE(next.Buffer, VK_NULL_HANDLE);
        {
            // The next step really published the moved proxy, so the check below
            // cannot pass because nothing was rewritten.
            DelayedComputeRead current(*m_Device, next.Buffer, next.Offset, sizeof(FluidBodyProxy), ReadTiming::Immediate);
            const std::vector<u8> now = current.Release();
            ASSERT_EQ(now.size(), sizeof(FluidBodyProxy));
            FluidBodyProxy published{};
            std::memcpy(&published, now.data(), sizeof(published));
            ASSERT_FLOAT_EQ(published.Position.x, -0.8f) << "the step did not publish the next proxies";
        }

        const std::vector<u8> bytes = read.Release();
        ASSERT_EQ(bytes.size(), sizeof(FluidBodyProxy));
        FluidBodyProxy seen{};
        std::memcpy(&seen, bytes.data(), sizeof(seen));
        seenX = seen.Position.x;
    };
    f32 shipped = 0.0f;
    ASSERT_NO_FATAL_FAILURE(delayedRead(false, shipped));
    EXPECT_FLOAT_EQ(shipped, 0.8f) << "the delayed collision read the NEXT step's proxies";
    f32 faulted = 0.0f;
    ASSERT_NO_FATAL_FAILURE(delayedRead(true, faulted));
    EXPECT_FLOAT_EQ(faulted, -0.8f) << "NEGATIVE CONTROL: in-place reuse did not reach the held read, so the test "
                                       "cannot see the race it exists for";
}

// The ray-traced skeletal palette: a deformation dispatch from an earlier frame
// keeps the pose it was queued with, even at a stable palette capacity.
TEST_F(VulkanPassSuite, SkeletalPaletteSurvivesADelayedRead)
{
    if (!m_Device->HasAsyncComputeQueue())
        GTEST_SKIP() << "A separate compute queue is needed to hold the old read.";

    TArray<Vertex> vertices;
    vertices.Add(Vertex({ 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, glm::vec2(0.0f)));
    vertices.Add(Vertex({ 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, glm::vec2(1.0f, 0.0f)));
    vertices.Add(Vertex({ 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, glm::vec2(0.0f, 1.0f)));
    TArray<u32> indices;
    indices.Add(0u);
    indices.Add(1u);
    indices.Add(2u);
    auto source = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
    BoneInfluence influence;
    influence.SetBoneData(0, /*boneId=*/0, /*weight=*/1.0f);
    for (u32 i = 0; i < 3u; ++i)
        source->SetVertexBoneData(i, influence);
    Submesh submesh;
    submesh.m_IndexCount = 3;
    submesh.m_VertexCount = 3;
    submesh.m_IsRigged = true;
    source->AddSubmesh(submesh);
    // A rigged mesh builds its influence stream only with a skeleton.
    source->SetSkeleton(Ref<Skeleton>::Create(static_cast<sizet>(1)));
    source->Build();
    ASSERT_TRUE(source->GetVertexBuffer());
    ASSERT_TRUE(source->GetBoneInfluenceBuffer()) << "the rigged mesh built no influence buffer";

    RayTracing::DeformedSurfaceCache cache;
    cache.SetEnabled(true);
    const RayTracing::DeformedSurfaceKey key{ .EntityId = 7u, .RestVertexBuffer = 1u };
    const std::array<glm::mat4, 1> first{ glm::translate(glm::mat4(1.0f), glm::vec3(0.25f, 0.0f, 0.0f)) };
    const std::array<glm::mat4, 1> second{ glm::translate(glm::mat4(1.0f), glm::vec3(0.75f, 0.0f, 0.0f)) };

    cache.BeginFrame();
    ASSERT_TRUE(cache.Acquire(key, true, source, first, 0u).DeviceAddress != 0u);
    cache.EndFrame();
    // The palette buffer claims binding 0 at construction (the report path);
    // it is the newest storage buffer there once EndFrame published it.
    const auto oldBuffer = BoundStorageRange(0u);
    ASSERT_NE(oldBuffer.Buffer, VK_NULL_HANDLE);
    const u64 paletteBytes = cache.GetStats().PaletteBytes;
    // The CAPACITY, which grows in steps; a second pose of the same surface
    // must reuse it, which is the stable-capacity case the reuse branch took.
    ASSERT_GE(paletteBytes, sizeof(glm::mat4));

    DelayedComputeRead read(*m_Device, oldBuffer.Buffer, oldBuffer.Offset, sizeof(glm::mat4));
    ASSERT_TRUE(read.IsPending());
    cache.BeginFrame();
    ASSERT_TRUE(cache.Acquire(key, true, source, second, 0u).DeviceAddress != 0u);
    cache.EndFrame();
    EXPECT_EQ(cache.GetStats().PaletteBytes, paletteBytes) << "the fixture must exercise a STABLE capacity";
    {
        // The next pose really was published, so the check below cannot pass
        // because nothing was rewritten.
        const auto newBuffer = BoundStorageRange(0u);
        ASSERT_NE(newBuffer.Buffer, VK_NULL_HANDLE);
        DelayedComputeRead current(*m_Device, newBuffer.Buffer, newBuffer.Offset, sizeof(glm::mat4), ReadTiming::Immediate);
        const std::vector<u8> now = current.Release();
        ASSERT_EQ(now.size(), sizeof(glm::mat4));
        glm::mat4 published(0.0f);
        std::memcpy(&published, now.data(), sizeof(published));
        ASSERT_FLOAT_EQ(published[3].x, 0.75f) << "EndFrame did not publish the next palette";
    }

    const std::vector<u8> bytes = read.Release();
    ASSERT_EQ(bytes.size(), sizeof(glm::mat4));
    glm::mat4 seen(0.0f);
    std::memcpy(&seen, bytes.data(), sizeof(seen));
    EXPECT_FLOAT_EQ(seen[3].x, 0.25f) << "the delayed deformation read the NEXT frame's palette";
}

TEST_F(VulkanPassSuite, SmallRayInputRewritesUseTheQueueAfterAddressExposure)
{
    // Cross the 64 KiB command limit and check the short final chunk too.
    constexpr u32 bytes = 64u * 1024u + sizeof(u32);
    const TArray<u8> rest(bytes, 0x37u);
    const TArray<u8> raised(bytes, 0xA5u);
    const TArray<u8> initial(bytes, 0xC3u);
    // Keep an earlier allocation live. In the pooled run a page-relative
    // write to offset zero would overwrite the neighbour or miss this slice.
    auto neighbour = VertexBuffer::Create(raised.GetData(), bytes);
    auto stream = VertexBuffer::Create(initial.GetData(), bytes);
    ASSERT_TRUE(neighbour && stream);
    const auto* guard = static_cast<VulkanVertexBuffer*>(neighbour.Raw());
    auto* buffer = static_cast<VulkanVertexBuffer*>(stream.Raw());
    std::cout << "[SmallRayInput] offset=" << buffer->GetBufferOffset()
              << " shared=" << (guard->GetVkBuffer() == buffer->GetVkBuffer())
              << " rayQueries=" << VulkanDevice::Get()->IsRayQueryEnabled() << '\n';
    const u64 storage = buffer->GetStorageAddress();
    ASSERT_NE(storage, 0u);
    EXPECT_EQ(storage, ResolveVulkanBufferView(stream->GetRHIHandle()).Address);
    SubmitFrame([&]
                { stream->SetData({ raised.GetData(), bytes }); });
    EXPECT_FALSE(buffer->IsCommandOrdered());
    const u64 address = stream->GetDeviceAddress();
    ASSERT_EQ(address, storage);
    SubmitFrame([&]
                { stream->SetData({ rest.GetData(), bytes }); });
    EXPECT_EQ(buffer->IsCommandOrdered(), VulkanDevice::Get()->IsRayQueryEnabled());
    EXPECT_EQ(stream->GetDeviceAddress(), address);
    DelayedComputeRead read(*m_Device, buffer->GetVkBuffer(), buffer->GetBufferOffset(), bytes, ReadTiming::Immediate);
    const auto actual = read.Release();
    ASSERT_EQ(actual.size(), bytes);
    EXPECT_EQ(std::memcmp(actual.data(), rest.GetData(), bytes), 0);
    DelayedComputeRead check(*m_Device, guard->GetVkBuffer(), guard->GetBufferOffset(), bytes, ReadTiming::Immediate);
    const auto untouched = check.Release();
    ASSERT_EQ(untouched.size(), bytes);
    EXPECT_EQ(std::memcmp(untouched.data(), raised.GetData(), bytes), 0);
}

// #1354: a deformed stream the records name as rewritten, but which no
// dispatch wrote this frame, is not trusted: RayTracingScene keeps the previous
// structure instead of building over it. Here the deformation pass never ran
// (an extraction with no frame behind it); the next frame's rollback offers
// the surface again and starts trusted.
TEST_F(VulkanPassSuite, ADeformedStreamNoDispatchWroteIsNotTrusted)
{
    TArray<Vertex> vertices;
    vertices.Add(Vertex({ 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, glm::vec2(0.0f)));
    vertices.Add(Vertex({ 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, glm::vec2(1.0f, 0.0f)));
    vertices.Add(Vertex({ 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, glm::vec2(0.0f, 1.0f)));
    TArray<u32> indices;
    indices.Add(0u);
    indices.Add(1u);
    indices.Add(2u);
    auto source = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
    BoneInfluence influence;
    influence.SetBoneData(0, /*boneId=*/0, /*weight=*/1.0f);
    for (u32 i = 0; i < 3u; ++i)
        source->SetVertexBoneData(i, influence);
    Submesh submesh;
    submesh.m_IndexCount = 3;
    submesh.m_VertexCount = 3;
    submesh.m_IsRigged = true;
    source->AddSubmesh(submesh);
    source->SetSkeleton(Ref<Skeleton>::Create(static_cast<sizet>(1)));
    source->Build();
    ASSERT_TRUE(source->GetBoneInfluenceBuffer()) << "the rigged mesh built no influence buffer";

    RayTracing::DeformedSurfaceCache cache;
    cache.SetEnabled(true);
    const RayTracing::DeformedSurfaceKey key{ .EntityId = 9u, .RestVertexBuffer = 1u };
    const std::array<glm::mat4, 1> pose{ glm::mat4(1.0f) };

    cache.BeginFrame();
    EXPECT_TRUE(cache.IsOutputTrusted()) << "an empty frame has nothing to distrust";
    const RayTracing::DeformedSurfaceBinding binding = cache.Acquire(key, true, source, pose, 0u);
    ASSERT_TRUE(binding.IsValid());
    cache.EndFrame();
    EXPECT_FALSE(cache.IsOutputTrusted()) << "a queued dispatch is not yet a written stream";

    // No SkeletalDeformPass this frame. The next one rolls the queue back and
    // counts it, offers the surface again at a NEW revision, and is trusted
    // only once its own dispatch is recorded.
    cache.BeginFrame();
    const RayTracing::DeformedSurfaceBinding again = cache.Acquire(key, true, source, pose, 0u);
    EXPECT_GT(again.ContentRevision, binding.ContentRevision) << "the rolled-back surface was not offered again";
    cache.EndFrame();
    EXPECT_FALSE(cache.IsOutputTrusted());
    cache.Shutdown();
    EXPECT_TRUE(cache.IsOutputTrusted());
}

// CodeRabbit on #2105: an entity drawing a source ANOTHER entity morphs (a
// crowd member in the individual fallback, a second character) submits morph
// hash 0 and the same palette every frame, while the morph pass rewrites the
// vertices under it. Its deformed stream must be rebuilt on that write, once.
// The unchanged frames before and after are the control: the cache skips a
// surface whose pose and rest surface did not move, so the redeform is the
// write's.
TEST_F(VulkanPassSuite, AnotherEntitysMorphWriteRedeformsASharedSourcesStream)
{
    TArray<Vertex> vertices;
    vertices.Add(Vertex({ 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, glm::vec2(0.0f)));
    vertices.Add(Vertex({ 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, glm::vec2(1.0f, 0.0f)));
    vertices.Add(Vertex({ 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, glm::vec2(0.0f, 1.0f)));
    TArray<u32> indices;
    indices.Add(0u);
    indices.Add(1u);
    indices.Add(2u);
    auto source = Ref<MeshSource>::Create(MoveTemp(vertices), MoveTemp(indices));
    BoneInfluence influence;
    influence.SetBoneData(0, /*boneId=*/0, /*weight=*/1.0f);
    for (u32 i = 0; i < 3u; ++i)
        source->SetVertexBoneData(i, influence);
    Submesh submesh;
    submesh.m_IndexCount = 3;
    submesh.m_VertexCount = 3;
    submesh.m_IsRigged = true;
    source->AddSubmesh(submesh);
    source->SetSkeleton(Ref<Skeleton>::Create(static_cast<sizet>(1)));
    source->Build();
    ASSERT_TRUE(source->GetBoneInfluenceBuffer()) << "the rigged mesh built no influence buffer";

    RayTracing::DeformedSurfaceCache cache;
    cache.SetEnabled(true);
    const RayTracing::DeformedSurfaceKey key{ .EntityId = 11u, .RestVertexBuffer = 1u };
    const std::array<glm::mat4, 1> pose{ glm::mat4(1.0f) };
    // One extraction and its recorded dispatches, as one frame: a queue left
    // unrecorded would be rolled back and offered again, a redeform the test
    // would then misread as the write's. Dispatch() counts what it handed the
    // backend; the census counts what reached vkCmdDispatch (a failed
    // pipeline drops a dispatch silently), and both must agree.
    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    constexpr const char* kDeformShader = "SkeletalDeformToBuffer";
    const auto frame = [&](u32& revision, u32& dispatched)
    {
        const auto before = api.GetComputeDispatchCensus()[kDeformShader];
        SubmitFrame(
            [&]
            {
                cache.BeginFrame();
                const RayTracing::DeformedSurfaceBinding binding = cache.Acquire(key, true, source, pose, /*morphStateHash=*/0u);
                revision = binding.ContentRevision;
                cache.EndFrame();
                dispatched = cache.Dispatch();
            });
        const auto after = api.GetComputeDispatchCensus()[kDeformShader];
        EXPECT_EQ(after.Recorded - before.Recorded, static_cast<u64>(dispatched)) << "a deformation dispatch never reached vkCmdDispatch";
        EXPECT_EQ(after.Dropped, before.Dropped);
    };

    u32 first = 0, firstDispatched = 0;
    frame(first, firstDispatched);
    ASSERT_EQ(firstDispatched, 1u) << "the first sight of the surface was not deformed";
    u32 held = 0, heldDispatched = 0;
    frame(held, heldDispatched);
    ASSERT_EQ(heldDispatched, 0u) << "an unchanged surface was deformed again: the control cannot isolate the write";
    ASSERT_EQ(held, first);

    // Another entity's morph pass rewrote the shared source.
    source->NoteMorphWrite();
    u32 written = 0, writtenDispatched = 0;
    frame(written, writtenDispatched);
    EXPECT_EQ(writtenDispatched, 1u) << "the shared source's rewrite left the stale deformed stream in place";
    EXPECT_GT(written, held);

    u32 after = 0, afterDispatched = 0;
    frame(after, afterDispatched);
    EXPECT_EQ(afterDispatched, 0u) << "the write was taken as a change every frame after it";
    EXPECT_EQ(after, written);
    cache.Shutdown();
}

// The ray-traced groom proxy's vertices: a same-shape deformed coat publishes a
// fresh vertex allocation per frame on Vulkan, so a BLAS build from an earlier
// frame keeps the strands it was recorded with. GroomSurfaceCache itself is
// another worktree's (#1533); this test only reads it.
TEST_F(VulkanPassSuite, GroomProxyVerticesSurviveADelayedRead)
{
    if (!m_Device->HasAsyncComputeQueue())
        GTEST_SKIP() << "A separate compute queue is needed to hold the old read.";
    // The CPU build's contract: a fresh allocation per frame. The GPU build
    // rewrites in place behind an all-commands barrier (#1533) and is pinned
    // by GroomProxyBuiltOnTheGpuMatchesTheCpuBuild.
    struct RestoreLever
    {
        bool Previous = Levers::GroomProxyOnCpu();
        ~RestoreLever()
        {
            Levers::SetGroomProxyOnCpu(Previous);
        }
    } restoreLever;
    Levers::SetGroomProxyOnCpu(true);

    using namespace OloEngine::GroomBindingTest;
    GridSurface grid = MakeGrid(8u);
    WeightAsHinge(grid);
    Ref<GroomAsset> groom = MakeCoat(96u, 8u, /*height*/ 0.6f);
    ASSERT_TRUE(groom);
    Ref<GroomBindingAsset> binding;
    GroomBindingBuildStats bindStats;
    std::string reason;
    ASSERT_TRUE(GroomBindingBuilder::Build(*groom, grid.View(2u), "DelayedReadBody", GroomBindingBuildSettings{},
                                           binding, bindStats, reason))
        << reason;

    const auto requestAt = [&](f32 degrees)
    {
        const glm::vec3 hinge{ 0.5f, 0.0f, 0.0f };
        glm::mat4 bend = glm::translate(glm::mat4(1.0f), hinge);
        bend = glm::rotate(bend, glm::radians(degrees), glm::vec3(0.0f, 0.0f, 1.0f));
        bend = glm::translate(bend, -hinge);
        const std::vector<glm::mat4> palette{ glm::mat4(1.0f), bend };
        GroomStrandRequest request;
        request.Groom = groom;
        request.Handle = 0x1526u;
        request.EntityID = 13;
        request.Transform = glm::mat4(1.0f);
        request.Color = glm::vec3(0.8f);
        request.WidthScale = 24.0f;
        request.ApparentPixelSize = 400.0f;
        GroomDeformationInputs inputs;
        inputs.Surface = grid.View(2u);
        inputs.Skinning = grid.Skinning(palette, palette, true);
        inputs.HasHistory = true;
        request.DeformationStats = EvaluateGroomRootTransforms(*groom, *binding, inputs, std::nullopt,
                                                               request.RootTransforms);
        request.Binding = binding;
        return request;
    };

    GPUScene scene;
    scene.InitializeGPU(GPUSceneCapacities{ .m_Instances = 4, .m_Geometries = 4 });
    RayTracing::GroomSurfaceCache cache;
    cache.SetEnabled(true);
    const GPUSceneGeometryKey geometryKey{ 13u, 0x1526u, std::numeric_limits<u32>::max() };
    VkDeviceSize vertexBytes = 0;
    const auto extract = [&](f32 degrees, u64 frame) -> VulkanBufferView
    {
        const std::array<GroomStrandRequest, 1> requests{ requestAt(degrees) };
        scene.BeginExtraction(frame, glm::vec3(0.0f));
        cache.Extract(scene, requests, true);
        (void)scene.EndExtraction();
        scene.Upload();
        const GPUSceneGeometry* record = scene.GetGeometryRecord(scene.FindGeometry(geometryKey));
        if (record == nullptr)
            return {};
        vertexBytes = static_cast<VkDeviceSize>(record->VertexCount) * sizeof(Vertex);
        return ResolveVulkanBufferView(RHI::ResourceHandle{ record->VertexBufferIndex, record->VertexBufferGeneration });
    };

    const auto oldBuffer = extract(10.0f, 1u);
    ASSERT_NE(oldBuffer.Buffer, VK_NULL_HANDLE) << "the coat produced no ray-traced proxy (stats: resident "
                                                << cache.GetStats().ResidentBytes << " B)";
    // The whole stream: strands rooted on the grid's unbent half keep their
    // bytes when the hinge bends, so a prefix can match across versions.
    const VkDeviceSize probeBytes = vertexBytes;
    ASSERT_GT(probeBytes, 0u);
    // The OLD bytes as the proxy wrote them, to compare the delayed read with.
    std::vector<u8> expected;
    {
        DelayedComputeRead snapshot(*m_Device, oldBuffer.Buffer, oldBuffer.Offset, probeBytes, ReadTiming::Immediate);
        expected = snapshot.Release();
    }
    ASSERT_EQ(expected.size(), static_cast<sizet>(probeBytes));
    DelayedComputeRead read(*m_Device, oldBuffer.Buffer, oldBuffer.Offset, probeBytes);
    ASSERT_TRUE(read.IsPending());

    // The same coat, bent further: the same shape, new deformed vertices.
    const auto newBuffer = extract(40.0f, 2u);
    ASSERT_NE(newBuffer.Buffer, VK_NULL_HANDLE);
    {
        // The next version really holds different strands, so the check below
        // cannot pass because nothing was rewritten.
        DelayedComputeRead current(*m_Device, newBuffer.Buffer, newBuffer.Offset, probeBytes, ReadTiming::Immediate);
        ASSERT_NE(current.Release(), expected) << "the bent coat published the same vertex bytes";
    }

    const std::vector<u8> bytes = read.Release();
    ASSERT_EQ(bytes.size(), static_cast<sizet>(probeBytes));
    EXPECT_EQ(bytes, expected) << "the delayed BLAS input read the NEXT frame's deformed strands";
    scene.Shutdown();
}

// #1257: spending the proxy refresh budget may retain the previous pose of
// the SAME resident representation, but never a representation evicted by the
// raster streaming consumer. This pins the live GPU Scene records that the AS
// consumer reads; actual BLAS/TLAS retirement remains the device RT suite's seam.
TEST_F(VulkanPassSuite, GroomStreamingEvictionRetiresProxyWhenRefreshBudgetIsSpent)
{
    struct RestoreLever
    {
        bool Previous = Levers::GroomProxyOnCpu();
        ~RestoreLever()
        {
            Levers::SetGroomProxyOnCpu(Previous);
        }
    } restoreLever;
    Levers::SetGroomProxyOnCpu(true);

    using namespace OloEngine::GroomBindingTest;
    GridSurface grid = MakeGrid(8u);
    WeightAsHinge(grid);
    Ref<GroomAsset> groom = MakeCoat(96u, 8u, 0.6f);
    ASSERT_TRUE(groom);
    Ref<GroomBindingAsset> binding;
    GroomBindingBuildStats bindStats;
    std::string reason;
    ASSERT_TRUE(GroomBindingBuilder::Build(*groom, grid.View(2u), "StreamingProxyBody",
                                           GroomBindingBuildSettings{}, binding, bindStats, reason))
        << reason;
    const std::vector<glm::mat4> palette{ glm::mat4(1.0f), glm::mat4(1.0f) };
    GroomStrandRequest request;
    request.Groom = groom;
    request.Binding = binding;
    request.Handle = 0x1257u;
    request.EntityID = 13;
    request.WidthScale = 24.0f;
    request.ApparentPixelSize = 400.0f;
    request.Build.MaxStrands = 96u;
    request.StreamingEnabled = true;
    request.StreamingKey = 0x12570001u;
    GroomDeformationInputs inputs;
    inputs.Surface = grid.View(2u);
    inputs.Skinning = grid.Skinning(palette, palette, true);
    inputs.HasHistory = true;
    request.DeformationStats = EvaluateGroomRootTransforms(*groom, *binding, inputs, std::nullopt,
                                                           request.RootTransforms);
    ASSERT_GT(request.DeformationStats.RootsDeformed, 0u);

    // Three controls: continuous pose, a smaller fallback, and a reloaded
    // identity whose geometry happens to match. The last must still invalidate.
    for (u32 mode = 0; mode < 3u; ++mode)
    {
        SCOPED_TRACE(mode);
        GPUScene scene;
        scene.InitializeGPU(GPUSceneCapacities{ .m_Instances = 4, .m_Geometries = 4 });
        RayTracing::GroomSurfaceCache cache;
        cache.SetEnabled(true);
        auto competing = request;
        competing.EntityID = 12;
        const std::array<GroomStrandRequest, 2> initial{ competing, request };
        scene.BeginExtraction(0x1257u, glm::vec3(0.0f));
        cache.Extract(scene, initial, true);
        (void)scene.EndExtraction();
        ASSERT_EQ(cache.GetStats().Rebuilds, 2u);
        const GPUSceneGeometryKey geometryKey{ 13u, 0x1257u, std::numeric_limits<u32>::max() };
        const GPUSceneInstanceKey instanceKey{ 13u, geometryKey, 0u };
        const GPUSceneHandle oldGeometry = scene.FindGeometry(geometryKey);
        const GPUSceneHandle oldInstance = scene.FindInstance(instanceKey);
        ASSERT_TRUE(scene.IsGeometryHandleLive(oldGeometry));
        ASSERT_TRUE(scene.IsInstanceHandleLive(oldInstance));
        const u32 oldVertexCount = scene.GetGeometryRecord(oldGeometry)->VertexCount;

        auto next = request;
        if (mode != 0u)
            next.StreamingKey = 0x12570002u;
        if (mode == 1u)
        {
            next.StreamingFloor = true;
            next.Build.MaxStrands = 48u;
        }
        // Extract accepts a candidate span and does not deduplicate it. Repeat
        // one bound candidate to spend the REAL fixed update budget with two
        // resident identities, rather than allocating millions of vertices.
        // This substitution does not test Scene's unique-entity publication.
        // Both entries were seeded together, so oldest-first sorting preserves
        // candidate order. CPU proxy builds avoid queued raw GPU-job aliases.
        std::vector<GroomStrandRequest> saturated(GroomProxyPolicy::UpdatesPerFrame, competing);
        saturated.push_back(next);
        scene.BeginExtraction(0x1257u, glm::vec3(0.0f));
        cache.Extract(scene, saturated, true);
        (void)scene.EndExtraction();
        EXPECT_EQ(cache.GetStats().Rebuilds, GroomProxyPolicy::UpdatesPerFrame);
        EXPECT_FALSE(cache.GetStats().Complete);
        if (mode == 0u)
        {
            EXPECT_EQ(cache.GetStats().RefreshDeferred, 1u);
            EXPECT_EQ(cache.GetStats().StreamingInvalidations, 0u);
            EXPECT_TRUE(scene.IsGeometryHandleLive(oldGeometry));
            EXPECT_TRUE(scene.IsInstanceHandleLive(oldInstance));
        }
        else
        {
            EXPECT_EQ(cache.GetStats().RefreshDeferred, 0u);
            EXPECT_EQ(cache.GetStats().StreamingInvalidations, 1u);
            EXPECT_EQ(cache.GetStats().ByReason[static_cast<sizet>(GroomProxyRefusalReason::BudgetExhausted)], 1u);
            EXPECT_FALSE(scene.IsGeometryHandleLive(oldGeometry)) << "the AS consumer still sees the evicted proxy";
            EXPECT_FALSE(scene.IsInstanceHandleLive(oldInstance)) << "the evicted coat remains in TLAS input";
            EXPECT_EQ(scene.GetLiveGeometryRecordBySlot(oldGeometry.m_Index, oldGeometry.m_Generation), nullptr);
            EXPECT_EQ(scene.GetLiveInstanceRecordBySlot(oldInstance.m_Index), nullptr);

            const std::array<GroomStrandRequest, 2> reload{ competing, next };
            scene.BeginExtraction(0x1257u, glm::vec3(0.0f));
            cache.Extract(scene, reload, true);
            (void)scene.EndExtraction();
            EXPECT_EQ(cache.GetStats().Rebuilds, 2u);
            EXPECT_TRUE(scene.IsGeometryHandleLive(scene.FindGeometry(geometryKey)));
            EXPECT_TRUE(scene.IsInstanceHandleLive(scene.FindInstance(instanceKey)));
            EXPECT_FALSE(scene.IsGeometryHandleLive(oldGeometry));
            EXPECT_FALSE(scene.IsInstanceHandleLive(oldInstance));
            if (mode == 1u)
            {
                const auto* record = scene.GetGeometryRecord(scene.FindGeometry(geometryKey));
                ASSERT_NE(record, nullptr);
                EXPECT_LT(record->VertexCount, oldVertexCount) << "the reload reconstructed the evicted fine tier";
            }
        }
        cache.Shutdown();
        scene.Shutdown();
    }
}

// #1533: the coat proxy built on the GPU (GroomProxyDeformToBuffer.comp) traces
// the coat the CPU build traces. One coat, one bent pose, built both ways; the
// ribbons' vertices compared to float rounding. Also pins that the GPU build
// dispatches inside the recording and that a CPU build dispatches nothing.
TEST_F(VulkanPassSuite, GroomProxyBuiltOnTheGpuMatchesTheCpuBuild)
{
    using namespace OloEngine::GroomBindingTest;
    GridSurface grid = MakeGrid(8u);
    WeightAsHinge(grid);
    Ref<GroomAsset> groom = MakeCoat(96u, 8u, /*height*/ 0.6f);
    ASSERT_TRUE(groom);
    Ref<GroomBindingAsset> binding;
    GroomBindingBuildStats bindStats;
    std::string reason;
    ASSERT_TRUE(GroomBindingBuilder::Build(*groom, grid.View(2u), "GpuProxyBody", GroomBindingBuildSettings{}, binding,
                                           bindStats, reason))
        << reason;

    const glm::vec3 hinge{ 0.5f, 0.0f, 0.0f };
    glm::mat4 bend = glm::translate(glm::mat4(1.0f), hinge);
    bend = glm::rotate(bend, glm::radians(30.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    bend = glm::translate(bend, -hinge);
    const std::vector<glm::mat4> palette{ glm::mat4(1.0f), bend };
    GroomStrandRequest request;
    request.Groom = groom;
    request.Handle = 0x1533u;
    request.EntityID = 14;
    request.Transform = glm::mat4(1.0f);
    request.Color = glm::vec3(0.8f);
    request.WidthScale = 24.0f;
    request.ApparentPixelSize = 400.0f;
    GroomDeformationInputs inputs;
    inputs.Surface = grid.View(2u);
    inputs.Skinning = grid.Skinning(palette, palette, true);
    inputs.HasHistory = true;
    request.DeformationStats =
        EvaluateGroomRootTransforms(*groom, *binding, inputs, std::nullopt, request.RootTransforms);
    request.Binding = binding;

    struct RestoreLever
    {
        bool Previous = Levers::GroomProxyOnCpu();
        ~RestoreLever()
        {
            Levers::SetGroomProxyOnCpu(Previous);
        }
    } restoreLever;
    const GPUSceneGeometryKey geometryKey{ 14u, 0x1533u, std::numeric_limits<u32>::max() };
    const auto build = [&](bool onCpu) -> std::vector<Vertex>
    {
        Levers::SetGroomProxyOnCpu(onCpu);
        GPUScene scene;
        scene.InitializeGPU(GPUSceneCapacities{ .m_Instances = 4, .m_Geometries = 4 });
        RayTracing::GroomSurfaceCache cache;
        cache.SetEnabled(true);
        u32 dispatched = 0u;
        SubmitFrame(
            [&]
            {
                const std::array<GroomStrandRequest, 1> requests{ request };
                scene.BeginExtraction(1u, glm::vec3(0.0f));
                cache.Extract(scene, requests, true);
                (void)scene.EndExtraction();
                scene.Upload();
                dispatched = cache.Dispatch();
            });
        EXPECT_EQ(dispatched, onCpu ? 0u : 1u) << (onCpu ? "the CPU build dispatched" : "the GPU build did not");
        std::vector<Vertex> vertices;
        if (const GPUSceneGeometry* record = scene.GetGeometryRecord(scene.FindGeometry(geometryKey)))
        {
            const auto* entry = VulkanRootObjectRegistry::Get().Lookup(
                RHI::ResourceHandle{ record->VertexBufferIndex, record->VertexBufferGeneration });
            if (entry != nullptr)
            {
                const VkDeviceSize bytes = static_cast<VkDeviceSize>(record->VertexCount) * sizeof(Vertex);
                const auto* vertex = static_cast<VulkanVertexBuffer*>(entry->Object);
                DelayedComputeRead read(*m_Device, vertex->GetVkBuffer(), vertex->GetBufferOffset(),
                                        bytes, ReadTiming::Immediate);
                const std::vector<u8> raw = read.Release();
                vertices.resize(raw.size() / sizeof(Vertex));
                std::memcpy(vertices.data(), raw.data(), vertices.size() * sizeof(Vertex));
            }
        }
        scene.Shutdown();
        cache.Shutdown();
        return vertices;
    };

    const std::vector<Vertex> cpu = build(true);
    const std::vector<Vertex> gpu = build(false);
    ASSERT_FALSE(cpu.empty()) << "the coat produced no ray-traced proxy";
    ASSERT_EQ(gpu.size(), cpu.size()) << "a segment the CPU dropped was written on the GPU";
    f32 worst = 0.0f;
    u32 zeros = 0u;
    for (sizet i = 0; i < cpu.size(); ++i)
    {
        worst = std::max(worst, glm::length(gpu[i].Position - cpu[i].Position));
        worst = std::max(worst, glm::length(gpu[i].Normal - cpu[i].Normal));
        worst = std::max(worst, glm::length(gpu[i].TexCoord - cpu[i].TexCoord));
        zeros += glm::length(gpu[i].Position) < 1.0e-12f ? 1u : 0u;
    }
    EXPECT_LT(zeros, static_cast<u32>(cpu.size() / 2u)) << "the GPU build left its vertex buffer as it was allocated";
    EXPECT_LT(worst, 1.0e-4f) << "the GPU build traces a different coat than the CPU build";
}

// L6 timing baselines for the per-dispatch staging allocations (issue #1526).
//
// On Vulkan every particle emit batch, fluid emit batch and nonempty fluid
// body-proxy step allocates a FRESH storage buffer and retires the last one
// through the deferred reclaim (the delayed-read tests above pin why). That is
// an allocation on a hot path, so it carries a baseline before it is treated
// as performance-safe. The GL twin (PerfRegressionTests.cpp) measures the same
// calls on GL's reuse path under gl_* keys.
//
// CPU submission cost only — the minimum over 20 calls recorded into one
// frame, the way several emitters in one frame would call them. The fluid
// proxy key has a no-proxy twin so the proxy staging's share of a step is the
// difference between two numbers taken the same way.
TEST_F(VulkanPassSuite, StagingAllocationsStayWithinCpuBaselines)
{
    ::testing::Test::RecordProperty("measurement_kind", "lower-bound cost");
    using namespace ::OloEngine::Tests::PerfBaseline;
    constexpr u32 kSamples = 20u;
    const auto minOf = [](std::array<u64, kSamples>& samples)
    { return *std::ranges::min_element(samples); };
    const auto timed = [](auto&& call) -> u64
    {
        const auto start = std::chrono::steady_clock::now();
        call();
        return static_cast<u64>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
    };
    const auto report = [](std::string_view key, u64 ns)
    {
        std::cout << "[BENCHMARK] " << key << ": " << ns << " ns/call\n";
        CheckPerfRegression(std::string(key), ns);
    };

    // -- GPU particle emit staging --------------------------------------------
    GPUParticleSystem particles(1u << 16);
    ASSERT_TRUE(particles.IsInitialized());
    ASSERT_TRUE(particles.GetShaderHealth().Emit);
    VulkanFrameArena::Get().BeginFrame(0);
    std::vector<GPUParticle> batch(64);
    for (u32 i = 0; i < batch.size(); ++i)
        batch[i].PositionLifetime = glm::vec4(static_cast<f32>(i) * 0.01f, 0.0f, 0.0f, 5.0f);
    SubmitFrame([&]()
                {
                    for (u32 i = 0; i < 5u; ++i)
                        particles.EmitParticles(batch); });
    const auto measureParticles = [&]() -> u64
    {
        std::array<u64, kSamples> samples{};
        SubmitFrame([&]()
                    {
                        for (u64& sample : samples)
                            sample = timed([&]() { particles.EmitParticles(batch); }); });
        return minOf(samples);
    };
    report("vk_particle_emit_staging_64", MeasureBenchmarkStableNs("vk_particle_emit_staging_64", measureParticles));

    // -- GPU fluid emit staging and body proxies ------------------------------
    GPUFluidSolver solver(4096);
    ASSERT_TRUE(solver.IsValid());
    FluidSolverParams params;
    params.BoundsMin = { -4.0f, -4.0f, -4.0f };
    params.BoundsMax = { 4.0f, 4.0f, 4.0f };
    params.SolverIterations = 1;
    std::vector<GPUFluidEmitEntry> entries(32);
    for (u32 i = 0; i < entries.size(); ++i)
        entries[i].Position = { static_cast<f32>(i % 8u) * 0.2f - 0.8f, static_cast<f32>(i / 8u) * 0.2f, 0.0f, 0.0f };
    std::array<FluidBodyProxy, 4> proxies{};
    for (u32 i = 0; i < proxies.size(); ++i)
    {
        proxies[i].Position = { -2.0f + static_cast<f32>(i), -2.0f, 0.0f, static_cast<f32>(FluidBodyProxyShape::Sphere) };
        proxies[i].Rotation = { 0.0f, 0.0f, 0.0f, 1.0f };
        proxies[i].HalfExtents = { 0.25f, 0.0f, 0.0f, 0.0f };
    }
    constexpr f32 kDt = 1.0f / 60.0f;
    SubmitFrame([&]()
                {
                    solver.Emit(entries);
                    solver.Step(params, kDt, proxies, {}); });
    // The emit AND the step that consumes it (#1543): Vulkan stages the batch
    // in that step, GL in the emit, so only the pair is the same work on both.
    // The staging's share is this minus fluid_step_no_proxies.
    const auto measureEmit = [&]() -> u64
    {
        std::array<u64, kSamples> samples{};
        SubmitFrame([&]()
                    {
                        for (u64& sample : samples)
                        {
                            sample = timed([&]()
                                           {
                                               solver.Emit(entries);
                                               solver.Step(params, kDt, {}, {});
                                           });
                        } });
        return minOf(samples);
    };
    const auto measureStep = [&](bool withProxies) -> u64
    {
        std::array<u64, kSamples> samples{};
        SubmitFrame([&]()
                    {
                        for (u64& sample : samples)
                        {
                            sample = withProxies ? timed([&]() { solver.Step(params, kDt, proxies, {}); })
                                                 : timed([&]() { solver.Step(params, kDt, {}, {}); });
                        } });
        return minOf(samples);
    };
    report("vk_fluid_emit_step_32", MeasureBenchmarkStableNs("vk_fluid_emit_step_32", measureEmit));
    report("vk_fluid_step_4_proxies",
           MeasureBenchmarkStableNs("vk_fluid_step_4_proxies", [&]()
                                    { return measureStep(true); }));
    report("vk_fluid_step_no_proxies",
           MeasureBenchmarkStableNs("vk_fluid_step_no_proxies", [&]()
                                    { return measureStep(false); }));

    // What the numbers above stand for (#1543): the staging takes frame-arena
    // ranges, so a frame of emits and proxy steps creates no device memory
    // allocation at all. A per-batch StorageBuffer::Create adds one per call.
    const auto liveAllocations = [&]() -> u64
    {
        std::array<VmaBudget, VK_MAX_MEMORY_HEAPS> budgets{};
        vmaGetHeapBudgets(m_Device->GetAllocator(), budgets.data());
        u64 count = 0u;
        for (const VmaBudget& budget : budgets)
            count += budget.statistics.allocationCount;
        return count;
    };
    auto& arena = VulkanFrameArena::Get();
    u64 before = 0u;
    u64 after = 0u;
    u64 stagedBytes = 0u;
    SubmitFrame([&]()
                {
                    before = liveAllocations();
                    const u64 stagedBefore = arena.GetConsumerBytesThisFrame(VulkanFrameArenaConsumer::DispatchStaging);
                    for (u32 i = 0; i < kSamples; ++i)
                    {
                        particles.EmitParticles(batch);
                        solver.Emit(entries);
                        solver.Step(params, kDt, proxies, {});
                    }
                    after = liveAllocations();
                    stagedBytes = arena.GetConsumerBytesThisFrame(VulkanFrameArenaConsumer::DispatchStaging) - stagedBefore; });
    EXPECT_EQ(after, before) << "per-dispatch staging allocated device memory";
    EXPECT_GE(stagedBytes, static_cast<u64>(kSamples) * (batch.size() * GPUParticle::GetSize() +
                                                         entries.size() * GPUFluidEmitEntry::GetSize() +
                                                         proxies.size() * FluidBodyProxy::GetSize()))
        << "the staging did not go through the frame arena";
}

// =============================================================================
// Virtual Shadow Maps on Vulkan (issue #702) — the FIRST shadow-pass case in
// this suite, which is why it is the last one in the file.
//
// VSM is not a graph node: ShadowRenderPass drives it directly, so this test
// drives the same API in the same order a frame does rather than going through
// RGBuilder. What it puts through the Vulkan backend is everything the OpenGL
// evidence tests cover plus the parts only Vulkan has:
//
//   * eleven shaders compiled and LINKED on a real device with OLO_VULKAN
//     defined — the branches that, before this, had never been parsed at all;
//   * ten SSBOs and two UBOs resolved through the Vulkan binding state, which
//     is where a std140/std430 layout disagreement surfaces;
//   * the R32UI physical pool as a storage image, and the 4096^2 raster scope
//     framebuffer, whose spec IS the render area on Vulkan — unlike GL, where a
//     stale spec is forgiven (the #691 lesson recorded in
//     ShadowRenderPass, where a 1024 spec rendered a quarter of each cascade);
//   * MultiDrawElementsIndirectCountRaw, which needs the drawIndirectCount
//     feature and silently drops the draw without it;
//   * the section 5 vertex-pull path — VSM_Depth's OLO_VULKAN branch reads the
//     VAO's stream 0 through SSBO_VERTEX_PULL rather than a vertex attribute.
//
// THE ASSERTION THAT MATTERS MOST IS THE FIXTURE'S, not this body's: TearDown
// requires zero validation errors, sync validation included. A descriptor
// mismatch, a missing barrier between the clear and the raster, or an image
// used in the wrong layout fails there even when every number below is right.
//
// What this does NOT prove is that the frame LOOKS right on Vulkan. The y-flip
// composition in VirtualShadowRasterStage.glsl is a claim about two conventions
// cancelling, and it is settled by comparing rendered frames between the
// backends in the editor, not here.
// =============================================================================
TEST_F(VulkanPassSuite, VirtualShadowMapRunsAFullFrameOnVulkan)
{
    struct RestoreLever
    {
        Levers::Tristate Previous = Levers::VulkanParallelRecording();
        ~RestoreLever()
        {
            Levers::SetVulkanParallelRecording(Previous);
        }
    } restoreLever;
    Levers::SetVulkanParallelRecording(Levers::Tristate::On);
    if (LowLevelTasks::FScheduler::Get().GetNumWorkers() == 0u)
    {
        LowLevelTasks::InitGameThreadId();
        Tasks::FNamedThreadManager::Get().AttachToThread(Tasks::ENamedThread::GameThread);
        LowLevelTasks::FScheduler::Get().StartWorkers();
    }
    VulkanFrameArena::Get().BeginFrame(0);

    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    // A 2048^2 pool (1024 pages) rather than the 4096^2 default: the clear
    // kernel dispatches one workgroup per PHYSICAL page, so the default runs
    // 4096 groups for a test that needs far fewer. Not smaller, though — at 256
    // pages this scene overruns the pool (PagesFailed = 35), and a test that
    // tolerates allocation failure cannot tell "the pool is small" from "the
    // free list is broken".
    VirtualShadowMapSettings settings;
    settings.Enabled = true;
    settings.PhysicalResolution = 2048;
    settings.Clip0HalfExtent = 2.0f;

    VirtualShadowMap vsm;
    vsm.Init(settings);
    ASSERT_TRUE(vsm.IsActive())
        << "VirtualShadowMap::Init refused on Vulkan. It clears its own Enabled flag when a shader "
           "fails to load, so this is a compile or link failure in one of the eleven VSM shaders — "
           "the log above names it.";

    // A synthetic scene depth, because page marking is what drives the whole
    // allocator: no depth buffer means no requests, no pages, and the raster
    // then has nothing to write into and every assertion below passes vacuously.
    constexpr u32 kDepthRes = 128;
    constexpr f32 kNear = 0.1f;
    constexpr f32 kFar = 500.0f;

    const glm::vec3 cameraPos{ 0.0f, 6.0f, 12.0f };
    const glm::mat4 view = glm::lookAt(cameraPos, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    const glm::mat4 projection = glm::perspective(glm::radians(60.0f), 1.0f, kNear, kFar);
    const glm::mat4 inverseViewProjection = glm::inverse(projection * view);

    const RHI::ResourceHandle sceneDepth =
        RenderCommand::CreateTexture2DHandle(kDepthRes, kDepthRes, RHI::Format::R32Float);
    ASSERT_TRUE(sceneDepth.IsValid());
    {
        // The depth value is COMPUTED from the distance we want the surface to
        // land at, not picked. A constant 0.5 seems like the obvious choice and
        // is badly wrong: a perspective depth buffer is so front-loaded that
        // 0.5 unprojects to ~0.2 units from the eye, so the marker requested
        // pages hugging the CAMERA while the caster sat 13 units away. The cull
        // then correctly found no dirty page under the cube, drew nothing, and
        // the empty pool read exactly like a broken raster on Vulkan.
        //
        // glm::perspective is RH_NO, so ndc_z = ((f + n) - 2fn/d) / (f - n) for
        // an eye distance d, and the window depth is ndc * 0.5 + 0.5.
        constexpr f32 kSurfaceDistance = 12.0f; // ~ the cube's distance from the eye
        constexpr f32 kNdcZ = ((kFar + kNear) - (2.0f * kFar * kNear) / kSurfaceDistance) / (kFar - kNear);
        constexpr f32 kWindowDepth = kNdcZ * 0.5f + 0.5f;
        static_assert(kWindowDepth > 0.0f && kWindowDepth < 1.0f,
                      "the synthetic depth must be in front of the far plane, or the marker treats it "
                      "as sky and requests nothing");

        const std::vector<f32> texels(static_cast<sizet>(kDepthRes) * kDepthRes, kWindowDepth);
        RenderCommand::UploadTextureSubImage2D(sceneDepth, kDepthRes, kDepthRes, RHI::Format::R32Float,
                                               texels.data());
    }
    const glm::vec3 lightDirection = glm::normalize(glm::vec3(0.7f, -0.45f, 0.0f));

    // Coincident cubes retain the original known depth coverage. Distinct
    // vertex arrays keep 96 raster batches, enough to exercise three recording
    // items and their private parameter uploads rather than one instanced draw.
    Ref<Mesh> cube = MeshPrimitives::CreateCube();
    ASSERT_TRUE(cube) << "MeshPrimitives::CreateCube returned null on Vulkan";
    const Ref<VertexArray> vao = cube->GetVertexArray();
    ASSERT_TRUE(vao) << "the cube has no vertex array — nothing to draw";
    ASSERT_TRUE(vao->GetIndexBuffer()) << "the cube has no index buffer";

    std::vector<ShadowMeshCaster> meshCasters;
    {
        ShadowMeshCaster caster{};
        caster.vaoID = vao->GetRHIHandle();
        caster.indexCount = vao->GetIndexBuffer()->GetCount();
        caster.baseIndex = 0;
        caster.transform = glm::scale(glm::mat4(1.0f), glm::vec3(4.0f));
        caster.WorldBounds = BoundingBox{ glm::vec3(-2.0f), glm::vec3(2.0f) };
        meshCasters.push_back(caster);
    }
    ASSERT_GT(meshCasters[0].indexCount, 0u);
    ASSERT_TRUE(meshCasters[0].vaoID.IsValid());
    std::vector<Ref<Mesh>> additionalCubes;
    for (u32 index = 1; index < 96; ++index)
    {
        auto mesh = MeshPrimitives::CreateCube();
        ASSERT_TRUE(mesh);
        auto caster = meshCasters.front();
        caster.vaoID = mesh->GetVertexArray()->GetRHIHandle();
        meshCasters.push_back(caster);
        additionalCubes.push_back(std::move(mesh));
    }

    const std::vector<ShadowSkinnedCaster> skinnedCasters;
    // Returns true: no casters carry bones here, and BoneUploader now reports
    // whether a palette reached the GPU so a failed upload can suppress its draw.
    const auto noBones = [](const ShadowSkinnedCaster&, UniformBuffer&)
    { return true; };

    // INSIDE SubmitFrame's recording bracket, which is not optional and not
    // obvious: on Vulkan every DispatchCompute/Draw issued outside a bracket is
    // a logged NO-OP that returns success. The first version of this test ran
    // the frames bare and scored 90 unimplemented-stub hits — an empty page table and
    // an all-sentinel pool that looked exactly like a broken raster. The other
    // tests in this suite never hit it because the render graph opens the
    // bracket for them; VSM is driven directly, so it has to open its own.
    const auto runFrame = [&](bool mark)
    {
        SubmitFrame(
            [&]
            {
                vsm.BeginFrame(lightDirection, cameraPos, glm::vec3(0.0f));
                // The cascades' and the atlas's default receiver bias (#1533).
                vsm.SetSamplingParams(1.0f, 200.0f, 2.0f, 0.01f, 2.0f);
                vsm.SubmitDynamicInvalidations(meshCasters, skinnedCasters, glm::vec3(0.0f));
                vsm.UpdatePages();
                vsm.RenderCasters(meshCasters, skinnedCasters, glm::vec3(0.0f), noBones);
                vsm.EndFrame();
                // Real forward draws rebind VSM sampling in every bucket item.
                // This used to upload one shared globals UBO, even with VSM
                // disabled; raster-only coverage never exercised the race.
                // Scene's caller preparation publishes the sampled pool before
                // the fork, so its transition is shared by every item.
                vsm.BindForSampling();
                api.RecordParallel(4u, [&](u32)
                                   { vsm.BindForSampling(); });
                if (mark)
                {
                    vsm.MarkRequiredPages(sceneDepth, kDepthRes, kDepthRes, inverseViewProjection,
                                          cameraPos);
                }
            });
    };

    // Three frames, because marking runs one frame BEHIND by construction: it
    // needs the depth buffer, which does not exist when the shadow pass runs.
    // Frame 1 marks, frame 2 allocates what frame 1 asked for and rasterizes
    // into it, frame 3 publishes the statistics frame 2 wrote (the readback is
    // deliberately a frame late so observing it never stalls the GPU). A
    // single-frame version of this test reads an empty page table and concludes
    // the raster is broken.
    runFrame(true);
    runFrame(true);
    runFrame(false);

    EXPECT_GT(api.GetParallelRecordingStats().Regions, 0u);
    EXPECT_GE(api.GetParallelRecordingStats().SecondariesExecuted, 7u);
    EXPECT_EQ(api.GetParallelRecordingStats().MergeConflicts, 0u);

    const VSM::Statistics stats = vsm.GetStatistics();
    GTEST_LOG_(INFO) << "Vulkan VSM: resident=" << stats.PagesResident << " drawn=" << stats.PagesDrawn
                     << " requested=" << stats.PagesRequested << " allocated=" << stats.PagesAllocated
                     << " failed=" << stats.PagesFailed << " drawInstances=" << stats.DrawInstances;

    // ALLOCATED, not RESIDENT. PagesResident is counted by the free-list kernel
    // at the TOP of a frame, before that frame allocates, so it reports the
    // steady state a long-running frame loop reaches — and this harness runs
    // three frames from a cold, fully-invalidated page table, where the count is
    // legitimately still zero. Asserting on it here would be asserting on the
    // harness's warm-up, not on VSM. The GL evidence test covers the steady
    // state (1094 resident, settling to zero redraws); what THIS test is for is
    // whether the Vulkan backend executes the chain at all.
    EXPECT_GT(stats.PagesAllocated, 0u)
        << "the allocator backed nothing on Vulkan. Either the marking kernel requested nothing — the "
           "synthetic depth never reached u_VSMSceneDepth, or the globals UBO did not, in which case "
           "the clip projections are identity and every unprojected position falls outside every clip "
           "level — or the free list is empty.";
    EXPECT_GT(stats.DrawInstances, 0u)
        << "the cull emitted no (caster x clip level) pair, so the indirect draw had an instance count "
           "of zero and the raster below could only ever write nothing";
    EXPECT_EQ(stats.PagesFailed, 0u) << "the 256-page pool could not satisfy every request";
    EXPECT_EQ(stats.CullOverflows, 0u) << "the cull dropped draw records — a CPU-side sizing bug";

    // Did the RASTER write anything? PagesDrawn counts pages the CLEAR kernel
    // reset, which happens whether or not a triangle then lands on them, so it
    // cannot answer this. The pool can: a cleared-but-never-drawn page still
    // holds the far sentinel, and an all-sentinel pool is exactly what "the
    // shaders ran and wrote nothing" looks like — indistinguishable from a
    // working frame on the CPU side, and the most expensive thing to
    // misdiagnose in this system.
    {
        const u32 res = vsm.GetPhysicalResolution();
        std::vector<u32> pool(static_cast<sizet>(res) * res, 0u);
        ASSERT_TRUE(RenderCommand::ReadTextureImage(vsm.GetPhysicalPoolHandle(), 0, RHI::Format::R32UInt,
                                                    pool.size() * sizeof(u32), pool.data()))
            << "could not read the VSM physical pool back on Vulkan";

        const auto written =
            static_cast<u32>(std::ranges::count_if(pool, [](u32 texel)
                                                   { return texel != 0xFFFFFFFFu; }));
        GTEST_LOG_(INFO) << "Vulkan VSM pool: " << written << " / " << pool.size() << " texels hold depth";
        EXPECT_GT(written, 0u)
            << "every texel of the physical pool is still the far sentinel. The compute kernels ran "
               "(pages are resident) but the depth RASTER wrote nothing. On Vulkan the first suspects "
               "are the raster framebuffer's spec — it IS the render area here, unlike GL — and "
               "MultiDrawElementsIndirectCountRaw, which needs the drawIndirectCount feature and drops "
               "the draw without it.";
    }

    vsm.Shutdown();
    RenderCommand::DeleteTexture(sceneDepth);

    // No facade call fell through to an unimplemented stub. A stub returns quietly, so
    // without this the pass could "succeed" having done nothing at all.
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore) << "VSM hit an unimplemented Vulkan facade path";
}

// =============================================================================
// #1342 — the renderer memory report on a real Vulkan device.
//
// Tracked committed bytes must reconcile with VMA's own per-heap totals TO THE BYTE; a
// compare-off view of a real texture array is an alias (no physical bytes); a released
// texture stays RETIRING until its reclaim generation completes (the delayed-fence case)
// and is then gone. The negative control books the view as backing and must turn the
// reconciliation to overCounted by exactly the backing's committed size: an allocator did
// not allocate twice, so a report that says it did is caught by the allocator itself.
// =============================================================================
TEST_F(VulkanPassSuite, MemoryReportReconcilesWithVmaAndCatchesAViewCountedAsBacking)
{
    auto& tracker = RendererMemoryTracker::GetInstance();
    const auto expectReconciled = [](const RendererMemoryReport& report, const char* step)
    {
        EXPECT_EQ(report.Reconciliation.Status, MemoryReconciliationStatus::Reconciled)
            << step << ": " << ToString(report.Reconciliation.Status) << ", VMA " << report.Reconciliation.ObservedAllocationBytes.value_or(0)
            << " vs tracked " << report.Reconciliation.TrackedCommittedBytes.value_or(0) << " (difference "
            << report.Reconciliation.DifferenceBytes.value_or(0) << ")";
    };

    const RendererMemoryReport before = tracker.BuildReport();
    ASSERT_EQ(before.Observation.Backend, MemoryBackend::Vulkan);
    ASSERT_TRUE(before.Observation.HasAllocatorTotals);
    expectReconciled(before, "fresh device");
    EXPECT_EQ(before.Observation.Residency,
              m_Device->IsMemoryBudgetEnabled() ? MemoryResidencyStatus::OsReported : MemoryResidencyStatus::AllocatorHeuristic)
        << "residency validity must say where the budget figure comes from";
    ASSERT_FALSE(before.Observation.Heaps.IsEmpty());
    for (const auto& heap : before.Observation.Heaps)
    {
        EXPECT_GT(heap.HeapSizeBytes, 0u);
        EXPECT_GE(heap.AllocatorBlockBytes, heap.AllocatorAllocationBytes);
    }

    Texture2DArraySpecification spec;
    spec.Width = 128;
    spec.Height = 128;
    spec.Layers = 4;
    spec.Format = Texture2DArrayFormat::DEPTH_COMPONENT32F;
    spec.DepthComparisonMode = true;

    Ref<Texture2DArray> backing = Texture2DArray::Create(spec);
    ASSERT_TRUE(backing);
    const RendererMemoryReport withBacking = tracker.BuildReport();
    expectReconciled(withBacking, "with the texture array");
    const u64 committed = withBacking.Gpu.CommittedBytes - before.Gpu.CommittedBytes;
    EXPECT_GE(committed, 128ull * 128ull * 4ull * 4ull) << "VMA committed less than the format needs";

    // The view: an alias, reconciled.
    const RHI::ResourceHandle view = RenderCommand::CreateDepthArrayCompareOffViewHandle(backing->GetRHIHandle(), spec.Layers);
    ASSERT_TRUE(view.IsValid());
    const RendererMemoryReport withView = tracker.BuildReport();
    expectReconciled(withView, "with the view");
    EXPECT_EQ(withView.Gpu.ResidentBytes(), withBacking.Gpu.ResidentBytes()) << "the view added physical bytes";
    EXPECT_EQ(withView.AliasCount - withBacking.AliasCount, 1u);
    EXPECT_EQ(withView.OrphanAliasCount, withBacking.OrphanAliasCount) << "the view did not find its backing by handle";
    RenderCommand::DeleteTexture(view);

    // Negative control: the same view booked as backing. The allocator catches it.
    {
        const bool previous = Levers::FaultCountAliasAsBacking();
        Levers::SetFaultCountAliasAsBacking(true);
        const RHI::ResourceHandle faultView = RenderCommand::CreateDepthArrayCompareOffViewHandle(backing->GetRHIHandle(), spec.Layers);
        const RendererMemoryReport faulted = tracker.BuildReport();
        Levers::SetFaultCountAliasAsBacking(previous);
        EXPECT_EQ(faulted.Reconciliation.Status, MemoryReconciliationStatus::OverCounted)
            << "a view booked as backing reconciled clean: the check cannot see a double count";
        EXPECT_EQ(faulted.Reconciliation.DifferenceBytes, -static_cast<i64>(committed));
        RenderCommand::DeleteTexture(faultView);
        expectReconciled(tracker.BuildReport(), "after removing the planted double count");
    }

    // Release: retiring until its generation completes, then gone.
    tracker.BeginPeakWindow();
    backing = nullptr;
    const RendererMemoryReport released = tracker.BuildReport();
    expectReconciled(released, "released, fence pending");
    EXPECT_EQ(released.Gpu.RetiringBytes - before.Gpu.RetiringBytes, committed)
        << "the released array left the books while its frames could still read it";
    for (u64 i = 0; i < VulkanDeferredReclaim::kFramesInFlight; ++i)
        VulkanDeferredReclaim::Get().NotifyFrameCompleted();
    const RendererMemoryReport reclaimed = tracker.BuildReport();
    expectReconciled(reclaimed, "reclaimed");
    EXPECT_EQ(reclaimed.Gpu.RetiringBytes, before.Gpu.RetiringBytes);
    EXPECT_EQ(reclaimed.Gpu.CommittedBytes, before.Gpu.CommittedBytes);

    GTEST_LOG_(INFO) << "Vulkan memory: array committed " << committed << " bytes; residency "
                     << ToString(before.Observation.Residency) << "; VMA allocation bytes "
                     << before.Observation.AllocationBytes << " in " << before.Observation.Heaps.Num() << " heaps";
}

// =============================================================================
// GroomExpandGuidesKernelMatchesTheCpuExpansion -- issue #1589.
//
// The Vulkan twin of GroomExpandGuidesParityTest: compute/GroomExpandGuides.comp
// compiled to SPIR-V, dispatched on the deformation buffer exactly as
// GroomRenderPass dispatches it -- the buffer a StreamCommandOrdered storage
// buffer whose bytes go up as a recorded transfer in the same frame as the
// dispatch -- and every record it writes held to ExpandGroomGuideDisplacements
// by the same rule (GroomExpandGuidesFixture.h), at two simulation budgets. The
// control breaks one slot's stand-in weights in the uploaded bytes and must be
// found in that slot alone.
// =============================================================================
TEST_F(VulkanPassSuite, GroomExpandGuidesKernelMatchesTheCpuExpansion)
{
    using namespace OloEngine::GroomExpandGuidesTest;
    const Ref<GroomAsset> groom = MakeVariedCoat(144u);
    ASSERT_TRUE(groom);
    Ref<ComputeShader> kernel = ComputeShader::Create("assets/shaders/compute/GroomExpandGuides.comp");
    ASSERT_TRUE(kernel && kernel->IsValid()) << "GroomExpandGuides.comp did not compile to SPIR-V";
    Ref<UniformBuffer> params = UniformBuffer::Create(UBOStructures::GroomExpandGuideParamsUBO::GetSize(),
                                                      ShaderBindingLayout::UBO_USER_0, "GroomExpandGuideParams");
    ASSERT_TRUE(params);

    const auto run = [&](const Budget& budget, u32 broken) -> KernelRun
    {
        PackedFrame packed = PackSparseFrame(*groom, budget);
        if (broken != GroomNoGuide)
        {
            BreakStandInWeights(packed.Bytes, packed.Layout, broken);
        }
        KernelRun out;
        out.Frame = packed.Frame;
        out.Layout = packed.Layout;
        Ref<StorageBuffer> buffer = StorageBuffer::Create(static_cast<u32>(packed.Bytes.size()),
                                                          ShaderBindingLayout::SSBO_GROOM_DEFORMATION,
                                                          StorageBufferUsage::StreamCommandOrdered);
        EXPECT_TRUE(buffer);
        if (!buffer)
        {
            return out;
        }
        UBOStructures::GroomExpandGuideParamsUBO block;
        block.Counts = packed.Dispatch.Counts;
        block.Bases = packed.Dispatch.Bases;
        block.Target = packed.Dispatch.Target;
        SubmitFrame(
            [&]
            {
                buffer->SetData(packed.Bytes.data(), static_cast<u32>(packed.Bytes.size()), 0u);
                params->SetData(&block, UBOStructures::GroomExpandGuideParamsUBO::GetSize());
                params->Bind();
                buffer->Bind();
                RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::BufferUpdate);
                kernel->Bind();
                RenderCommand::DispatchCompute(packed.Dispatch.Groups, 1u, 1u);
                RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::VertexAttribArray);
            });
        out.Records.resize(out.Frame.DisplacementCount);
        buffer->GetData(out.Records.data(),
                        static_cast<u32>(out.Records.size() * sizeof(GroomDeformDisplacementRecord)),
                        static_cast<u32>(out.Layout.DisplacementBase * 16u));
        return out;
    };

    for (const u32 keepEvery : { 2u, 4u })
    {
        SCOPED_TRACE("keep every " + std::to_string(keepEvery) + " guide slots");
        const Budget budget = MakeBudget(*groom, keepEvery, true);
        ASSERT_TRUE(budget.StandIns);
        const Reference cpu = ExpandOnCpu(budget);
        const KernelRun gpu = run(budget, GroomNoGuide);
        ASSERT_EQ(gpu.Records.size(), static_cast<sizet>(cpu.Current.Num()));
        EXPECT_LT(gpu.Frame.SourceCount, gpu.Frame.DisplacementCount);
        const Comparison result = Compare(gpu, cpu, true);
        EXPECT_TRUE(result.WrongSlots.empty())
            << result.WrongSlots.size() << " slots disagree, first "
            << (result.WrongSlots.empty() ? 0u : result.WrongSlots.front());
        std::printf("[GroomExpandGuidesParity] Vulkan keep 1/%u: %u simulated points -> %u expanded, max error "
                    "%.3e m\n",
                    keepEvery, gpu.Frame.SourceCount, gpu.Frame.DisplacementCount, static_cast<f64>(result.MaxError));
    }

    // The control.
    const Budget budget = MakeBudget(*groom, 4u, true);
    const u32 broken = FindSlotWithTwoStandIns(budget);
    ASSERT_NE(broken, GroomNoGuide) << "the fixture has no slot with two weighted stand-ins";
    const Comparison tampered = Compare(run(budget, broken), ExpandOnCpu(budget), true);
    ASSERT_EQ(tampered.WrongSlots.size(), 1u) << "the broken weight was not caught, or it leaked into other slots";
    EXPECT_EQ(tampered.WrongSlots.front(), broken);
}

// =============================================================================
// A 3D texture uploaded INSIDE a frame is a copy recorded on that frame's
// command buffer (#1594), not a blocking one-shot: a coat volume baked mid-frame
// took the one-shot every time, and each one waited for every frame in flight
// to drain -- a GPU frame or more of CPU stall per bake at a camera cut.
//
// Contract: the texels land bit for bit (read back raw at the frame's tail),
// the upload leaves the image in the sampled layout in the tracker straight
// away (a volume is bound through a persistent heap slot, which no bind-time
// transition reaches), the registry is seeded with that layout (the heap
// resolver serves only a texture at rest in it), and no stub is hit.
// =============================================================================
TEST_F(VulkanPassSuite, ATexture3DUploadedInsideAFrameIsRecordedAndLandsInTheSampledLayout)
{
    VulkanFrameArena::Get().BeginFrame(0);
    auto& api = static_cast<VulkanRendererAPI&>(RenderCommand::GetRendererAPI());
    const u64 stubsBefore = api.GetUnimplementedStubHitCount();

    Texture3DSpecification spec;
    spec.Width = 4u;
    spec.Height = 3u;
    spec.Depth = 5u;
    spec.Format = Texture3DFormat::RGBA16F;
    spec.Repeat = false;
    Ref<Texture3D> volume = Texture3D::Create(spec);
    ASSERT_TRUE(volume);
    const u64 native = RHI::ResourceRegistry::Get().ResolveNativeForBackend(volume->GetRHIHandle());
    ASSERT_NE(native, 0u);
    const auto image = reinterpret_cast<VkImage>(native);

    // Quarter steps are exact in a half, so the readback compares bit for bit.
    const sizet channels = static_cast<sizet>(spec.Width) * spec.Height * spec.Depth * 4u;
    std::vector<u16> halves(channels);
    for (sizet i = 0; i < channels; ++i)
    {
        halves[i] = glm::packHalf1x16(static_cast<f32>(i) * 0.25f - 30.0f);
    }
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(channels * sizeof(u16));

    VkBuffer readbackBuffer = VK_NULL_HANDLE;
    VkDeviceMemory readbackMemory = VK_NULL_HANDLE;
    {
        VkBufferCreateInfo bufferInfo{};
        bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = bytes;
        bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ASSERT_EQ(vkCreateBuffer(m_Device->GetDevice(), &bufferInfo, nullptr, &readbackBuffer), VK_SUCCESS);
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(m_Device->GetDevice(), readbackBuffer, &requirements);
        VkPhysicalDeviceMemoryProperties memoryProperties{};
        vkGetPhysicalDeviceMemoryProperties(m_Device->GetPhysicalDevice(), &memoryProperties);
        u32 memoryType = UINT32_MAX;
        constexpr VkMemoryPropertyFlags kHostFlags =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (u32 i = 0; i < memoryProperties.memoryTypeCount; ++i)
        {
            if ((requirements.memoryTypeBits & (1u << i)) != 0u &&
                (memoryProperties.memoryTypes[i].propertyFlags & kHostFlags) == kHostFlags)
            {
                memoryType = i;
                break;
            }
        }
        ASSERT_NE(memoryType, UINT32_MAX) << "no host-visible coherent memory type for the volume readback";
        VkMemoryAllocateInfo allocInfo{};
        allocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocInfo.allocationSize = requirements.size;
        allocInfo.memoryTypeIndex = memoryType;
        ASSERT_EQ(vkAllocateMemory(m_Device->GetDevice(), &allocInfo, nullptr, &readbackMemory), VK_SUCCESS);
        ASSERT_EQ(vkBindBufferMemory(m_Device->GetDevice(), readbackBuffer, readbackMemory, 0), VK_SUCCESS);
    }

    const VkImageSubresourceRange whole{ VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u };
    const VkImageLayout sampled = VulkanDevice::Get()->GetSampledImageLayout();
    VkImageLayout afterUpload = VK_IMAGE_LAYOUT_MAX_ENUM;
    // No gtest fatals inside the recording bracket (a fatal there skips
    // EndRecording and cascades): the lambda only records what it saw.
    SubmitFrame(
        [&]()
        {
            EXPECT_TRUE(volume->SetData(halves.data(), static_cast<u32>(bytes))) << "the in-frame upload was not recorded";
            afterUpload = api.LayoutTracker().CurrentLayout(image, whole);

            // Readback tail, through the engine barrier so the tracker stays true.
            RHI::Barrier toCopy{};
            toCopy.Resource = volume->GetRHIHandle();
            toCopy.Before = RHI::Access::ShaderSampleRead;
            toCopy.After = RHI::Access::TransferRead;
            api.IssueBarrierBatch(MemoryBarrierFlags::None, std::span{ &toCopy, 1 });
            VkBufferImageCopy region{};
            region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u };
            region.imageExtent = { spec.Width, spec.Height, spec.Depth };
            vkCmdCopyImageToBuffer(m_Cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readbackBuffer, 1, &region);
            VkMemoryBarrier2 toHost{};
            toHost.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
            toHost.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
            toHost.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            toHost.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
            toHost.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
            VkDependencyInfo dep{};
            dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
            dep.memoryBarrierCount = 1;
            dep.pMemoryBarriers = &toHost;
            vkCmdPipelineBarrier2(m_Cmd, &dep);
        });

    EXPECT_EQ(afterUpload, sampled) << "the in-frame upload did not leave the volume in the sampled layout";
    const auto* info = VulkanImageInfoRegistry::Get().Lookup(image);
    ASSERT_NE(info, nullptr);
    EXPECT_EQ(info->InitialLayout, sampled) << "the registry was not seeded with the sampled layout, so the heap "
                                               "resolver refuses the volume";
    EXPECT_EQ(api.GetUnimplementedStubHitCount(), stubsBefore);

    void* mapped = nullptr;
    ASSERT_EQ(vkMapMemory(m_Device->GetDevice(), readbackMemory, 0, VK_WHOLE_SIZE, 0, &mapped), VK_SUCCESS);
    const auto* readBack = static_cast<const u16*>(mapped);
    sizet wrong = 0;
    for (sizet i = 0; i < channels; ++i)
    {
        wrong += readBack[i] != halves[i] ? 1u : 0u;
    }
    vkUnmapMemory(m_Device->GetDevice(), readbackMemory);
    vkDestroyBuffer(m_Device->GetDevice(), readbackBuffer, nullptr);
    vkFreeMemory(m_Device->GetDevice(), readbackMemory, nullptr);
    EXPECT_EQ(wrong, 0u) << "the recorded upload did not land the texels it was handed";
}

TEST_F(VulkanPassSuite, ReflectionHitFootprintProjectsAndBoundsTheActualShaderGradients)
{
    auto shader = ComputeShader::Create("assets/shaders/tests/ShaderUnit_ReflectionRayFootprint.glsl");
    ASSERT_TRUE(shader && shader->IsValid());
    using Footprints = std::array<std::array<f32, 4>, 5>;
    auto output = StorageBuffer::Create(sizeof(Footprints), 32, StorageBufferUsage::DynamicCopy);
    ASSERT_TRUE(output);
    SubmitFrame([&]()
                {
                    output->Bind();
                    shader->Bind();
                    RenderCommand::DispatchCompute(1, 1, 1); });

    Footprints actual{};
    output->GetData(&actual, sizeof(actual));
    // The fixture maps two metres to four U repeats and one metre to one V
    // repeat. A quarter-metre cone spans 1/2 U and 1/4 V. Mirroring changes
    // the sign of U. Grazing spans 1/2 U times the maximum projection of 8.
    constexpr Footprints expected{ {
        { -0.5f, 0.0f, 0.0f, 0.25f },
        { 0.5f, 0.0f, 0.0f, 0.25f },
        { 0.0f, 0.25f, -4.0f, 0.0f },
        {}, // degenerate triangle
        {}, // non-finite cone
    } };
    for (sizet caseIndex = 0; caseIndex < expected.size(); ++caseIndex)
    {
        SCOPED_TRACE(caseIndex);
        for (sizet channel = 0; channel < expected[caseIndex].size(); ++channel)
            EXPECT_NEAR(actual[caseIndex][channel], expected[caseIndex][channel], 1e-6f);
    }
}

#endif // OLO_WITH_VULKAN
