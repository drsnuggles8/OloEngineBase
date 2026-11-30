// =============================================================================
// ShaderStageContractTest.cpp
//
// Within-shader contract checks that catch silent half-built shaders
// before the editor surfaces them as "the post-process pass renders a
// black screen" or "selection outline shader compiles but never produces
// pixels".
//
// What this test does
// -------------------
//   For every production .glsl with a `#type fragment` stage, *except*
//   those whose file name contains "Depth" (the engine convention for
//   shadow-map / depth pre-pass shaders that intentionally write only
//   `gl_FragDepth` via the rasterizer and declare zero `out` variables):
//     1. Compile to SPIR-V.
//     2. Reflect `stage_outputs`.
//     3. Assert there is at least one fragment output (one of
//        `layout(location = N) out vec4 ...`). A fragment shader with
//        zero outputs writes nothing — the entire pass is a no-op.
//
// Why this isn't caught by shaderc
// --------------------------------
//   Empty-output fragment shaders compile cleanly under shaderc; the
//   GLSL spec doesn't require at least one output. They only fail when
//   you try to render into a framebuffer that expects a color attachment.
//   The editor *does* render into such framebuffers, so an empty
//   fragment shader silently produces a black pass.
//
// Classification: shaderpipe.
// =============================================================================

#include "OloEnginePCH.h"

#include <gtest/gtest.h>
#include <spirv_cross/spirv_cross.hpp>

#include "OloEngine/Renderer/Commands/RenderCommand.h"
#include "OloEngine/Renderer/GBuffer.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "ShaderHarness.h"

#include <algorithm>
#include <array>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;
        namespace SH = ShaderHarness;

        struct Failure
        {
            std::string ShaderPath;
            std::string Detail;
        };

        // The working directory at PROCESS START — some other test in this
        // binary chdir()s, so a relative path resolved inside a test body can
        // miss the file (see RendererShutdownTest for the same note).
        const fs::path s_StartCwd = fs::current_path();

        /// Walk up from the start cwd until `relative` resolves, so the test
        /// works from the repo root or from inside a build directory.
        [[nodiscard]] fs::path ResolveRepoFile(const char* relative)
        {
            std::error_code ec;
            for (fs::path dir = s_StartCwd; !dir.empty(); dir = dir.parent_path())
            {
                if (fs::path candidate = dir / relative; fs::exists(candidate, ec))
                    return candidate;
                if (!dir.has_relative_path())
                    break;
            }
            return s_StartCwd / relative; // report the path we looked for
        }

        [[nodiscard]] std::string StripWhitespace(std::string_view text)
        {
            std::string out;
            out.reserve(text.size());
            for (const char c : text)
            {
                if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
                    out += c;
            }
            return out;
        }
    } // namespace

    TEST(ShaderStageContract, EveryFragmentShaderDeclaresAtLeastOneOutput)
    {
        const fs::path root = SH::ResolveShaderRoot();
        ASSERT_FALSE(root.empty());
        const auto shaders = SH::EnumerateProductionShaders(root);
        ASSERT_FALSE(shaders.empty());

        shaderc::Compiler compiler;
        ASSERT_TRUE(compiler.IsValid());

        u32 fragmentStagesChecked = 0;
        std::vector<Failure> failures;

        for (const auto& path : shaders)
        {
            // Two classes of fragment shaders legitimately declare zero
            // color outputs:
            //   1. Depth-only passes (shadow maps + depth pre-passes) —
            //      identified by "Depth" in the file name.
            //   2. Occlusion-query proxy passes (`OcclusionProxy.glsl`) —
            //      rendered with color writes disabled.
            // Both write depth via the rasterizer and don't need a colour
            // attachment.
            if (const std::string fileName = path.filename().generic_string(); fileName.contains("Depth") || fileName == "OcclusionProxy.glsl")
                continue;

            const std::string source = SH::ReadWholeFile(path);
            auto stages = SH::SplitByType(source);

            for (const auto& [kind, stageSource] : stages)
            {
                if (kind != shaderc_glsl_fragment_shader)
                    continue;

                auto result = SH::CompileStageToSpv(path, stageSource, kind, root, compiler);
                if (result.GetCompilationStatus() != shaderc_compilation_status_success)
                    continue; // ShaderCompilationTest's responsibility.

                ++fragmentStagesChecked;
                try
                {
                    spirv_cross::Compiler refl(std::vector<u32>(result.cbegin(), result.cend()));
                    const auto& outputs = refl.get_shader_resources().stage_outputs;
                    if (outputs.empty())
                    {
                        failures.push_back({ path.generic_string(),
                                             "fragment stage declares zero outputs — pass writes "
                                             "nothing and renders silently as black." });
                    }
                }
                catch (...)
                {
                }
            }
        }

        EXPECT_GT(fragmentStagesChecked, 0u);

        if (!failures.empty())
        {
            std::ostringstream oss;
            oss << failures.size() << " fragment shader(s) declare zero outputs:\n";
            for (const auto& f : failures)
                oss << "----\n"
                    << f.ShaderPath << "\n    " << f.Detail << "\n";
            FAIL() << oss.str();
        }
    }

    // -------------------------------------------------------------------------
    // EveryVertexShaderWritesGlPosition
    //
    // A vertex shader that doesn't assign `gl_Position` compiles cleanly
    // under shaderc but produces undefined clip-space coordinates — the
    // primitives get clipped or rasterized at random screen locations, so
    // the entire pass renders nothing useful. This bug class is silent at
    // build time and shows up as "the model disappeared after I edited
    // its shader" in OloEditor.
    //
    // Detection: a substring search on the vertex stage source for
    // `gl_Position`. Robust enough for the engine's shader style —
    // every legitimate vertex shader contains the literal token, and a
    // shader that uses it inside an `#if 0` block already fails to
    // render in production. SPIR-V reflection would be technically
    // sharper (look for `OpStore` to the `BuiltInPosition` decorated
    // variable) but the cost/benefit doesn't justify it here.
    // -------------------------------------------------------------------------
    TEST(ShaderStageContract, EveryVertexShaderWritesGlPosition)
    {
        const fs::path root = SH::ResolveShaderRoot();
        ASSERT_FALSE(root.empty());
        const auto shaders = SH::EnumerateProductionShaders(root);
        ASSERT_FALSE(shaders.empty());

        u32 vertexStagesChecked = 0;
        std::vector<Failure> failures;

        for (const auto& path : shaders)
        {
            const std::string source = SH::ReadWholeFile(path);
            auto stages = SH::SplitByType(source);

            // Shaders using tessellation write gl_Position from the
            // tess-evaluation stage, not the vertex stage. The vertex
            // stage in those shaders legitimately just forwards attributes.
            bool hasTessEval = false;
            for (const auto& [kind, _] : stages)
                if (kind == shaderc_glsl_tess_evaluation_shader)
                {
                    hasTessEval = true;
                    break;
                }
            if (hasTessEval)
                continue;

            for (const auto& [kind, stageSource] : stages)
            {
                if (kind != shaderc_glsl_vertex_shader)
                    continue;
                ++vertexStagesChecked;

                // A shared-stage include (WaterVertexStage, the impostor card's
                // FoliageImpostorVertexStage) puts the gl_Position write inside
                // include/; the contract is on the text the compiler sees.
                std::string expandedStage = stageSource;
                for (const std::string& includePath : SH::IncludedPaths(stageSource))
                {
                    const fs::path included = SH::ResolveInclude(root, includePath);
                    expandedStage += SH::ReadWholeFile(included);
                    for (const fs::path& dependency : SH::IncludeClosure(root, included))
                        expandedStage += SH::ReadWholeFile(dependency);
                }
                if (expandedStage.find("gl_Position") == std::string::npos)
                {
                    failures.push_back({ path.generic_string(),
                                         "vertex stage never references gl_Position — "
                                         "primitives produce undefined clip coordinates "
                                         "and the pass renders nothing." });
                }
            }
        }

        EXPECT_GT(vertexStagesChecked, 0u);

        if (!failures.empty())
        {
            std::ostringstream oss;
            oss << failures.size() << " vertex shader(s) never assign gl_Position:\n";
            for (const auto& f : failures)
                oss << "----\n"
                    << f.ShaderPath << "\n    " << f.Detail << "\n";
            FAIL() << oss.str();
        }
    }

    // -------------------------------------------------------------------------
    // DecalGBufferOutputLocationsMatchTheirDrawAttachmentMaps (issue #770)
    //
    // DecalRenderPass::ExecuteOnGBuffer switches a per-mode draw-attachment map
    // before dispatching each decal packet, and that map routes fragment output
    // LOCATION n to the G-Buffer attachment named at slot n. So the rule across
    // all four G-Buffer decal shaders is: **a fragment output's location must
    // equal the G-Buffer RT index the mode writes**.
    //
    // Decal_GBuffer_Normal.glsl broke it — it declared `layout(location = 0)`
    // against the map {NoAttachment, 1, NoAttachment, NoAttachment,
    // NoAttachment}, so location 0 landed on GL_NONE / VK_ATTACHMENT_UNUSED and
    // attachment 1 was fed from a location the shader never wrote. The decal
    // drew, passed depth, and wrote nothing — on BOTH backends, with no error
    // (GL discards the write silently; Vulkan's validation layer only warns).
    //
    // Both mirrors are checked here so a one-sided edit can't pass: the shader
    // locations come from SPIR-V reflection, and the C++ maps are matched as
    // whitespace-stripped source text (clang-format-proof; a rename fails
    // loudly, which is the intent).
    // -------------------------------------------------------------------------
    TEST(ShaderStageContract, DecalGBufferOutputLocationsMatchTheirDrawAttachmentMaps)
    {
        struct DecalModeCase
        {
            const char* Shader;
            DrawDecalCommand::DecalMode Mode;
            std::set<u32> ExpectedLocations;
            const char* Why;
        };

        // The draw-attachment map is DecalGBufferDrawAttachments (RenderCommand.h),
        // the one list DecalRenderPass draws with and DeferredOpaqueDecalPass
        // declares its pipelines with; read from the function, not from source
        // text. Location i of a mode writes attachment map[i], and a written
        // location must be its own RT index (#770). One entry per G-Buffer
        // attachment: a short list would value-initialize the tail to 0, which
        // is attachment 0, not "nowhere".
        const DecalModeCase kModes[] = {
            { "Decal_GBuffer.glsl", DrawDecalCommand::DecalMode::Albedo, { 0u }, "Albedo writes RT0 only" },
            { "Decal_GBuffer_Normal.glsl", DrawDecalCommand::DecalMode::Normal, { 1u }, "Normal writes RT1 only" },
            { "Decal_GBuffer_RMA.glsl", DrawDecalCommand::DecalMode::RMA, { 0u, 1u }, "RMA writes RT0.a and RT1.zw" },
            { "Decal_GBuffer_Emissive.glsl", DrawDecalCommand::DecalMode::Emissive, { 2u }, "Emissive writes RT2 only" },
        };
        static_assert(kDecalGBufferAttachmentCount == static_cast<u32>(std::to_underlying(GBuffer::Count)),
                      "one decal draw-map entry per G-Buffer attachment");

        const fs::path root = SH::ResolveShaderRoot();
        ASSERT_FALSE(root.empty());

        shaderc::Compiler compiler;
        ASSERT_TRUE(compiler.IsValid());

        for (const auto& mode : kModes)
        {
            SCOPED_TRACE(mode.Shader);

            const auto map = DecalGBufferDrawAttachments(mode.Mode);
            std::set<u32> mapped;
            for (u32 location = 0; location < map.size(); ++location)
            {
                if (map[location] == RHI::NoAttachment)
                    continue;
                EXPECT_EQ(map[location], location) << "location " << location << " must write its own RT index (" << mode.Why << ")";
                mapped.insert(location);
            }
            EXPECT_EQ(mapped, mode.ExpectedLocations)
                << "DecalGBufferDrawAttachments changed for this mode (" << mode.Why
                << "). If it genuinely changed, update BOTH it and the shader's output location.";

            const fs::path path = root / mode.Shader;
            ASSERT_TRUE(fs::exists(path)) << path.generic_string();

            std::set<u32> locations;
            bool sawFragmentStage = false;
            for (const auto& [kind, stageSource] : SH::SplitByType(SH::ReadWholeFile(path)))
            {
                if (kind != shaderc_glsl_fragment_shader)
                    continue;
                sawFragmentStage = true;

                auto result = SH::CompileStageToSpv(path, stageSource, kind, root, compiler);
                ASSERT_EQ(result.GetCompilationStatus(), shaderc_compilation_status_success)
                    << result.GetErrorMessage();

                spirv_cross::Compiler refl(std::vector<u32>(result.cbegin(), result.cend()));
                for (const auto& out : refl.get_shader_resources().stage_outputs)
                    locations.insert(refl.get_decoration(out.id, spv::DecorationLocation));
            }
            EXPECT_TRUE(sawFragmentStage);

            EXPECT_EQ(locations, mode.ExpectedLocations)
                << mode.Why << " — every fragment output location must equal the G-Buffer RT index the "
                << "mode's draw-attachment map assigns it, or the write lands on no attachment (#770).";
        }
    }

    // -------------------------------------------------------------------------
    // VulkanVertexPullShadersExposeNoFixedFunctionInputs (issue #955)
    //
    // Vulkan pipelines deliberately publish an empty fixed-function vertex-input
    // state. Mesh shaders therefore read VAO stream 0 through the engine-wide
    // vertex-pull SSBO at binding 57. A fixed layout(location=N) input compiles
    // successfully, but vkCreateGraphicsPipelines then reports VUID-07904 for
    // every declared attribute and the bake consumes undefined vertex data.
    //
    // Compile the exact production Vulkan branch and reflect both sides of the
    // contract: no stage inputs, plus every pull stream the draw shape requires.
    // The positive binding assertions prevent an empty-input shader that never
    // reads its vertex/instance data from satisfying the test accidentally.
    // -------------------------------------------------------------------------
    TEST(ShaderStageContract, VulkanVertexPullShadersExposeNoFixedFunctionInputs)
    {
        struct PullContract
        {
            const char* m_Shader;
            std::set<u32> m_RequiredBindings;
        };
        const PullContract contracts[] = {
            { "Impostor_Bake.glsl", { ShaderBindingLayout::SSBO_VERTEX_PULL } },
            { "Foliage_Instance.glsl", { ShaderBindingLayout::SSBO_VERTEX_PULL, ShaderBindingLayout::SSBO_BONE_PULL } },
            { "Foliage_Depth.glsl", { ShaderBindingLayout::SSBO_VERTEX_PULL, ShaderBindingLayout::SSBO_BONE_PULL } },
            { "Foliage_Instance_GBuffer.glsl", { ShaderBindingLayout::SSBO_VERTEX_PULL, ShaderBindingLayout::SSBO_BONE_PULL } },
            { "Foliage_Impostor.glsl", { ShaderBindingLayout::SSBO_VERTEX_PULL, ShaderBindingLayout::SSBO_BONE_PULL } },
            { "Foliage_Impostor_GBuffer.glsl", { ShaderBindingLayout::SSBO_VERTEX_PULL, ShaderBindingLayout::SSBO_BONE_PULL } },
            // The forward prepass twins (issue #1474), on the same vertex stages.
            { "Foliage_Instance_DepthNormal.glsl", { ShaderBindingLayout::SSBO_VERTEX_PULL, ShaderBindingLayout::SSBO_BONE_PULL } },
            { "Foliage_Impostor_DepthNormal.glsl", { ShaderBindingLayout::SSBO_VERTEX_PULL, ShaderBindingLayout::SSBO_BONE_PULL } },
            // The two debug overlays (#1669). Nothing drew them on Vulkan, so
            // nothing built their pipelines, until their passes declared them:
            // from then on the precache built one in every session.
            { "ForwardPlusDebug.glsl", { ShaderBindingLayout::SSBO_VERTEX_PULL } },
            { "VirtualDebugOverlay.glsl", { ShaderBindingLayout::SSBO_VERTEX_PULL } },
        };

        const fs::path root = SH::ResolveShaderRoot();
        ASSERT_FALSE(root.empty());

        shaderc::Compiler compiler;
        ASSERT_TRUE(compiler.IsValid());

        for (const auto& contract : contracts)
        {
            SCOPED_TRACE(contract.m_Shader);
            const fs::path path = root / contract.m_Shader;
            ASSERT_TRUE(fs::exists(path)) << path.generic_string();

            bool sawVertexStage = false;
            for (const auto& [kind, stageSource] : SH::SplitByType(SH::ReadWholeFile(path)))
            {
                if (kind != shaderc_glsl_vertex_shader)
                    continue;
                sawVertexStage = true;

                const auto result = SH::CompileVulkanBackendStageToSpv(path, stageSource, kind, root, compiler);
                ASSERT_EQ(result.GetCompilationStatus(), shaderc_compilation_status_success)
                    << result.GetErrorMessage();

                spirv_cross::Compiler reflection(std::vector<u32>(result.cbegin(), result.cend()));
                const auto resources = reflection.get_shader_resources();
                EXPECT_TRUE(resources.stage_inputs.empty())
                    << "VulkanPipelineBuilder publishes no fixed-function vertex attributes; "
                       "the Vulkan stage must pull every required stream.";

                std::set<u32> storageBindings;
                for (const auto& buffer : resources.storage_buffers)
                    storageBindings.insert(reflection.get_decoration(buffer.id, spv::DecorationBinding));
                for (const u32 binding : contract.m_RequiredBindings)
                    EXPECT_TRUE(storageBindings.contains(binding))
                        << "missing required vertex-pull SSBO binding " << binding;
            }
            EXPECT_TRUE(sawVertexStage);
        }
    }

    // -------------------------------------------------------------------------
    // FullGBufferWritersMatchTheProductionAttachmentNumericTypes (issue #955)
    //
    // The table is not a test-side copy: GBuffer.cpp creates its real draw and
    // resolve framebuffers from GBuffer::s_ColorAttachmentFormats. Reflect every
    // full writer against that same production-owned ordering so moving an int
    // output onto a float attachment (or vice versa) fails before Vulkan reports
    // undefined values at draw time.
    // -------------------------------------------------------------------------
    TEST(ShaderStageContract, FullGBufferWritersMatchTheProductionAttachmentNumericTypes)
    {
        static constexpr std::array s_Writers = {
            "PBR_GBuffer.glsl",
            "PBR_GBuffer_Skinned.glsl",
            "Skybox_GBuffer.glsl",
            "LightCube_GBuffer.glsl",
            "InfiniteGrid_GBuffer.glsl",
            "Terrain_GBuffer.glsl",
            "Terrain_Voxel_GBuffer.glsl",
            "Terrain_VoxelGreedy_GBuffer.glsl",
            "Foliage_Instance_GBuffer.glsl",
            "Foliage_Impostor_GBuffer.glsl",
            "VirtualMeshGBuffer.glsl",
            "VirtualMeshletGBuffer.glsl",
        };

        const fs::path root = SH::ResolveShaderRoot();
        ASSERT_FALSE(root.empty());
        shaderc::Compiler compiler;
        ASSERT_TRUE(compiler.IsValid());

        for (const char* shader : s_Writers)
        {
            SCOPED_TRACE(shader);
            const fs::path path = root / shader;
            ASSERT_TRUE(fs::exists(path)) << path.generic_string();

            bool sawFragmentStage = false;
            for (const auto& [kind, stageSource] : SH::SplitByType(SH::ReadWholeFile(path)))
            {
                if (kind != shaderc_glsl_fragment_shader)
                    continue;
                sawFragmentStage = true;

                const auto result = SH::CompileVulkanBackendStageToSpv(path, stageSource, kind, root, compiler);
                ASSERT_EQ(result.GetCompilationStatus(), shaderc_compilation_status_success)
                    << result.GetErrorMessage();

                spirv_cross::Compiler reflection(std::vector<u32>(result.cbegin(), result.cend()));
                const auto& outputs = reflection.get_shader_resources().stage_outputs;
                ASSERT_EQ(outputs.size(), GBuffer::s_ColorAttachmentFormats.size())
                    << "a full G-Buffer writer must define every attachment, including BakedGI";

                std::set<u32> locations;
                for (const auto& output : outputs)
                {
                    const u32 location = reflection.get_decoration(output.id, spv::DecorationLocation);
                    ASSERT_LT(location, GBuffer::s_ColorAttachmentFormats.size());
                    locations.insert(location);

                    const auto baseType = reflection.get_type(output.type_id).basetype;
                    const auto format = GBuffer::s_ColorAttachmentFormats[location];
                    const auto expectedType = format == FramebufferTextureFormat::RED_INTEGER
                                                  ? spirv_cross::SPIRType::Int
                                                  : spirv_cross::SPIRType::Float;
                    EXPECT_EQ(baseType, expectedType)
                        << "fragment output location " << location
                        << " has a numeric class incompatible with its production G-Buffer attachment";
                }

                EXPECT_EQ(locations.size(), GBuffer::s_ColorAttachmentFormats.size());
                for (u32 location = 0; location < GBuffer::s_ColorAttachmentFormats.size(); ++location)
                    EXPECT_TRUE(locations.contains(location)) << "missing G-Buffer output location " << location;
            }
            EXPECT_TRUE(sawFragmentStage);
        }
    }

    // -------------------------------------------------------------------------
    // EveryGBufferNormalWriterSharesTheOneRoundingEncoder (issue #1874)
    //
    // RT1 is RGBA16F, and the target's own float-to-half conversion rounds
    // toward zero on NVIDIA OpenGL. include/GBufferNormalEncode.glsl rounds
    // the octahedral pair to the nearest half itself, so a stored normal is
    // within half a step and unbiased. Nine writers once carried their own
    // copy of the encoder; a new copy would silently skip the rounding. The
    // writers' compile (the test above) proves each one finds a definition;
    // this counts that there is exactly one, and that it still rounds.
    // -------------------------------------------------------------------------
    TEST(ShaderStageContract, EveryGBufferNormalWriterSharesTheOneRoundingEncoder)
    {
        const fs::path root = SH::ResolveShaderRoot();
        ASSERT_FALSE(root.empty());

        u32 scanned = 0;
        std::vector<std::string> definitions;
        for (const auto& entry : fs::recursive_directory_iterator(root))
        {
            if (!entry.is_regular_file() || entry.path().extension() != ".glsl")
                continue;
            ++scanned;
            const std::string source = SH::ReadWholeFile(entry.path());
            for (sizet at = source.find("vec2 octEncodeGB("); at != std::string::npos; at = source.find("vec2 octEncodeGB(", at + 1))
                definitions.push_back(fs::relative(entry.path(), root).generic_string());
        }
        ASSERT_GT(scanned, 200u) << "the shader scan found almost nothing; is the shader root right?";
        EXPECT_EQ(definitions, std::vector<std::string>{ "include/GBufferNormalEncode.glsl" })
            << "octEncodeGB must have exactly one definition; a writer includes include/GBufferNormalEncode.glsl";

        const std::string encoder = SH::ReadWholeFile(root / "include" / "GBufferNormalEncode.glsl");
        const auto count = [&encoder](std::string_view needle)
        {
            u32 n = 0;
            for (sizet at = encoder.find(needle); at != std::string::npos; at = encoder.find(needle, at + 1))
                ++n;
            return n;
        };
        EXPECT_EQ(count("return vec2(oloRoundToHalfFloat(n.x), oloRoundToHalfFloat(n.y));"), 1u)
            << "the encoder must round both components to the half grid before the target converts them";
        EXPECT_EQ(count("roundEven("), 1u) << "ties round to even, as an IEEE conversion would";
    }

    // -------------------------------------------------------------------------
    // Renderer2DOutputsMatchUiCompositeCallbackDrawAttachments (issue #957)
    //
    // UIComposite starts with a colour-only fullscreen blit, but its callback
    // invokes Renderer2D, whose fragment stages write the colour, entity-ID,
    // and view-normal attachment locations. On Vulkan the active draw map is
    // the dynamic-rendering attachment contract: leaving it at {0} causes
    // validation to report the two Renderer2D MRT outputs as unavailable.
    //
    // Reflect every shared Renderer2D batch shader, then bind that result to
    // the production callback's exact draw map. The test deliberately checks
    // the source-owned map as well as the SPIR-V output locations, so removing
    // either side cannot silently reintroduce the validation noise.
    // -------------------------------------------------------------------------
    TEST(ShaderStageContract, Renderer2DOutputsMatchUiCompositeCallbackDrawAttachments)
    {
        const fs::path passSource = ResolveRepoFile("OloEngine/src/OloEngine/Renderer/Passes/UICompositeRenderPass.cpp");
        ASSERT_TRUE(fs::exists(passSource)) << "could not locate UICompositeRenderPass.cpp from cwd " << s_StartCwd.string();
        const std::string passText = StripWhitespace(SH::ReadWholeFile(passSource));
        ASSERT_FALSE(passText.empty());
        EXPECT_NE(passText.find("renderer2DAttachments={0u,1u,2u}"), std::string::npos)
            << "UIComposite's Renderer2D callback must expose each of the batcher's MRT locations to Vulkan dynamic rendering.";
        EXPECT_NE(passText.find("context.SetDrawBuffers(renderer2DAttachments)"), std::string::npos)
            << "the Renderer2D callback must switch away from UIComposite's colour-only background-blit draw map.";

        const fs::path pipelineSource = ResolveRepoFile("OloEngine/src/OloEngine/Renderer/RenderPipeline.cpp");
        ASSERT_TRUE(fs::exists(pipelineSource)) << "could not locate RenderPipeline.cpp from cwd " << s_StartCwd.string();
        const std::string pipelineText = StripWhitespace(SH::ReadWholeFile(pipelineSource));
        ASSERT_FALSE(pipelineText.empty());
        // RT0 carries the composition space (#1353): RGBA8 in SDR, RGBA16F when
        // the HDR post chain is on.
        EXPECT_NE(pipelineText.find("uiCompositeDesc.Attachments={postToneMapFormat,RGResourceFormat::R32Int,RGResourceFormat::RG16Float}"), std::string::npos)
            << "UIComposite's graph resource must back every Renderer2D callback output with a matching attachment.";
        EXPECT_NE(pipelineText.find("postToneMapFormat=config.HdrPostChain?RGResourceFormat::RGBA16Float:RGResourceFormat::RGBA8UNorm;"), std::string::npos)
            << "UIComposite's colour attachment must stay RGBA8 in SDR and become RGBA16F only for the HDR post chain.";

        static constexpr std::array s_Shaders = {
            "Renderer2D_Quad.glsl",
            "Renderer2D_Polygon.glsl",
            "Renderer2D_Circle.glsl",
            "Renderer2D_Line.glsl",
            "Renderer2D_Text.glsl",
        };
        const std::set<u32> expectedLocations = { 0u, 1u, 2u };
        static constexpr std::array expectedTypes = {
            spirv_cross::SPIRType::Float,
            spirv_cross::SPIRType::Int,
            spirv_cross::SPIRType::Float,
        };

        const fs::path root = SH::ResolveShaderRoot();
        ASSERT_FALSE(root.empty());
        shaderc::Compiler compiler;
        ASSERT_TRUE(compiler.IsValid());

        for (const char* shader : s_Shaders)
        {
            SCOPED_TRACE(shader);
            const fs::path path = root / shader;
            ASSERT_TRUE(fs::exists(path)) << path.generic_string();

            bool sawFragmentStage = false;
            for (const auto& [kind, stageSource] : SH::SplitByType(SH::ReadWholeFile(path)))
            {
                if (kind != shaderc_glsl_fragment_shader)
                    continue;
                sawFragmentStage = true;

                const auto result = SH::CompileVulkanBackendStageToSpv(path, stageSource, kind, root, compiler);
                ASSERT_EQ(result.GetCompilationStatus(), shaderc_compilation_status_success)
                    << result.GetErrorMessage();

                spirv_cross::Compiler reflection(std::vector<u32>(result.cbegin(), result.cend()));
                std::set<u32> outputLocations;
                for (const auto& output : reflection.get_shader_resources().stage_outputs)
                {
                    const u32 location = reflection.get_decoration(output.id, spv::DecorationLocation);
                    outputLocations.insert(location);
                    ASSERT_LT(location, expectedTypes.size());
                    EXPECT_EQ(reflection.get_type(output.type_id).basetype, expectedTypes[location])
                        << "Renderer2D output location " << location
                        << " must match UIComposite's RGBA8/R32I/RG16F attachment type.";
                }
                EXPECT_EQ(outputLocations, expectedLocations)
                    << "every Renderer2D fragment output must be backed by UIComposite's callback draw map.";
            }
            EXPECT_TRUE(sawFragmentStage);
        }
    }
} // namespace OloEngine::Tests
