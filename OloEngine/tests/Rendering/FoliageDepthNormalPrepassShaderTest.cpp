// =============================================================================
// FoliageDepthNormalPrepassShaderTest.cpp
//
// Issue #1474 put forward foliage in the forward depth-normal prepass.
// FoliageRenderPass then draws the same leaves with the colour programs at
// GL_LEQUAL, so the prepass must carve exactly the colour draw's depth, or the
// colour pass leaves pixels unshaded under depth it did not write.
//
// The INSTANCED program is its own prepass (#1840): a separate twin on
// NVIDIA's GL text route compiled the shared invariant vertex stage a last bit
// apart (gl-shader-route.md rule 6). Pinned below: it writes the view normal
// and returns, on the prepass flag, only after all of its discards.
//
// The IMPOSTOR keeps its twin, Foliage_Impostor_DepthNormal.glsl, which rests
// on four structural facts, pinned here:
//
//   * each twin's vertex stage is its colour program's shared include, with the
//     same instance-forwarding define, and that include declares
//     `invariant gl_Position` (two programs, one depth);
//   * each twin discards what its colour program discards: the same number of
//     discards in the instance pair, and the impostor pair compiling the shared
//     discard rule with the same OLO_FOLIAGE_IMPOSTOR_ALPHA_BLENDED choice;
//   * each twin writes scene attachment 2 and nothing else (CommandDispatch
//     masks every other attachment during the prepass);
//   * the normal goes through the one forward view-normal encode.
//
// Whether the twins draw the right pixels on a GPU is
// ForwardScreenSpaceAOEvidenceTest's foliage cells.
//
// OLO_TEST_LAYER: unit
// =============================================================================

#include "OloEnginePCH.h"
#include "OloEngine/Renderer/ShaderSourceScan.h"
#include "ShaderHarness.h"

#include <gtest/gtest.h>
#include <shaderc/shaderc.hpp>

#include <string>

namespace OloEngine::Tests
{
    namespace
    {
        namespace SH = OloEngine::Tests::ShaderHarness;
        using OloEngine::ShaderSourceScan::DefinesOutsideComments;
        using OloEngine::ShaderSourceScan::MentionsOutsideComments;

        struct Stages
        {
            std::string Vertex;
            std::string Fragment;
        };

        [[nodiscard]] Stages Load(const char* name)
        {
            Stages stages;
            for (const auto& [kind, stage] : SH::SplitByType(SH::ReadWholeFile(SH::ResolveShaderRoot() / name)))
            {
                if (kind == shaderc_glsl_vertex_shader)
                    stages.Vertex = stage;
                else if (kind == shaderc_glsl_fragment_shader)
                    stages.Fragment = stage;
            }
            return stages;
        }

        // Source with // and /* */ comments removed, so a comment quoting a
        // token can neither satisfy nor break a count.
        [[nodiscard]] std::string StripComments(const std::string& src)
        {
            std::string out;
            out.reserve(src.size());
            for (std::size_t i = 0; i < src.size(); ++i)
            {
                if (src.compare(i, 2, "//") == 0)
                {
                    while (i < src.size() && src[i] != '\n')
                        ++i;
                    out += '\n';
                }
                else if (src.compare(i, 2, "/*") == 0)
                {
                    const auto end = src.find("*/", i + 2);
                    i = end == std::string::npos ? src.size() : end + 1;
                }
                else
                {
                    out += src[i];
                }
            }
            return out;
        }

        [[nodiscard]] int CountOutsideComments(const std::string& src, const std::string& token)
        {
            const std::string code = StripComments(src);
            int count = 0;
            for (auto at = code.find(token); at != std::string::npos; at = code.find(token, at + token.size()))
                ++count;
            return count;
        }

        struct Twin
        {
            const char* Prepass;
            const char* Colour;
            const char* VertexInclude;
        };

        constexpr Twin kTwins[] = {
            { "Foliage_Impostor_DepthNormal.glsl", "Foliage_Impostor.glsl", "FoliageImpostorVertexStage.glsl" },
        };
    } // namespace

    TEST(FoliageDepthNormalPrepassShader, EachTwinRunsItsColourProgramsInvariantVertexStage)
    {
        for (const Twin& twin : kTwins)
        {
            SCOPED_TRACE(twin.Prepass);
            const Stages prepass = Load(twin.Prepass);
            const Stages colour = Load(twin.Colour);
            ASSERT_FALSE(prepass.Vertex.empty());
            ASSERT_FALSE(colour.Vertex.empty());

            const std::string include = std::string("include/") + twin.VertexInclude;
            EXPECT_TRUE(MentionsOutsideComments(prepass.Vertex, include)) << "the twin no longer includes " << include;
            EXPECT_TRUE(MentionsOutsideComments(colour.Vertex, include)) << twin.Colour << " no longer includes " << include;
            EXPECT_EQ(DefinesOutsideComments(prepass.Vertex, "OLO_INSTANCE_NO_FORWARD"),
                      DefinesOutsideComments(colour.Vertex, "OLO_INSTANCE_NO_FORWARD"))
                << "the twin and its colour program compile the shared vertex stage differently";

            const std::string stage = SH::ReadWholeFile(SH::ResolveShaderRoot() / "include" / twin.VertexInclude);
            EXPECT_EQ(CountOutsideComments(stage, "invariant gl_Position;"), 1)
                << twin.VertexInclude << " lost `invariant gl_Position`: the prepass twin and the colour program are "
                                         "two programs, and nothing else makes their depth equal for the colour pass's GL_LEQUAL test";
        }
    }

    TEST(FoliageDepthNormalPrepassShader, EachTwinDiscardsWhatItsColourProgramDiscards)
    {
        for (const Twin& twin : kTwins)
        {
            SCOPED_TRACE(twin.Prepass);
            const Stages prepass = Load(twin.Prepass);
            const Stages colour = Load(twin.Colour);
            ASSERT_FALSE(prepass.Fragment.empty());
            ASSERT_FALSE(colour.Fragment.empty());

            EXPECT_EQ(CountOutsideComments(prepass.Fragment, "discard;"), CountOutsideComments(colour.Fragment, "discard;"))
                << "the twin's discards no longer match its colour program's";
            EXPECT_EQ(DefinesOutsideComments(prepass.Fragment, "OLO_FOLIAGE_IMPOSTOR_ALPHA_BLENDED"),
                      DefinesOutsideComments(colour.Fragment, "OLO_FOLIAGE_IMPOSTOR_ALPHA_BLENDED"))
                << "the twin compiles the shared impostor discard rule differently from its colour program";
        }

        // The impostor pair's discards live in the shared sampling include, so
        // the counts above are 0 == 0 there: pin that both fragments take them
        // from that include and call its one entry point.
        for (const char* impostor : { "Foliage_Impostor_DepthNormal.glsl", "Foliage_Impostor.glsl" })
        {
            const Stages stages = Load(impostor);
            EXPECT_TRUE(MentionsOutsideComments(stages.Fragment, "include/FoliageImpostorSampling.glsl")) << impostor;
            EXPECT_EQ(CountOutsideComments(stages.Fragment, "SampleImpostorCard()"), 1) << impostor;
        }
    }

    // The instanced program as its own prepass (#1840): the prepass draw keeps
    // exactly the fragments the colour draw keeps, because it returns only
    // after every discard, and it stores the view normal the AO passes read.
    TEST(FoliageDepthNormalPrepassShader, TheInstancedProgramIsItsOwnPrepass)
    {
        const Stages colour = Load("Foliage_Instance.glsl");
        ASSERT_FALSE(colour.Fragment.empty());
        EXPECT_EQ(CountOutsideComments(colour.Fragment, "layout(location = 2) out vec2 o_ViewNormal;"), 1)
            << "the instanced program does not declare scene attachment 2's view normal";
        EXPECT_EQ(CountOutsideComments(colour.Fragment, "o_ViewNormal = oloForwardViewNormalOutput(u_View,"), 1)
            << "the instanced program does not encode through include/ViewNormalOutput.glsl";

        // Two prepass branches: depth only (w > 1.5, before the surface is
        // sampled) and depth + normal (w > 0.5, after the normal is written).
        // Both must come after the LAST discard, or the colour draw drops a
        // fragment the prepass kept, and both must return.
        const std::string code = StripComments(colour.Fragment);
        const sizet lastDiscard = code.rfind("discard;");
        const sizet depthOnly = code.find("if (u_ImpostorParams1.w > 1.5)");
        const sizet depthNormal = code.find("if (u_ImpostorParams1.w > 0.5)");
        const sizet normal = code.find("o_ViewNormal = oloForwardViewNormalOutput(u_View,");
        ASSERT_NE(lastDiscard, std::string::npos);
        ASSERT_NE(depthOnly, std::string::npos) << "the instanced program has no depth-only prepass branch";
        ASSERT_NE(depthNormal, std::string::npos) << "the instanced program has no depth-normal prepass branch";
        EXPECT_GT(depthOnly, lastDiscard) << "the depth-only prepass returns before a discard the colour draw runs";
        EXPECT_GT(depthNormal, lastDiscard) << "the depth-normal prepass returns before a discard the colour draw runs";
        EXPECT_LT(depthOnly, depthNormal) << "the depth-only branch must come first: w = 2 also passes w > 0.5";
        EXPECT_LT(normal, depthNormal) << "the depth-normal prepass returns before it writes the view normal";
        for (const sizet branch : { depthOnly, depthNormal })
        {
            const sizet close = code.find('}', branch);
            const sizet ret = code.find("return;", branch);
            EXPECT_TRUE(ret != std::string::npos && ret < close) << "a prepass branch does not return";
        }
        EXPECT_EQ(CountOutsideComments(colour.Fragment, "u_ImpostorParams1.w"), 2)
            << "the prepass flag lane has another reader";

        // The impostor's colour draw writes the same view normal its twin
        // writes, so neither foliage colour program leaves attachment 2 undefined.
        const Stages impostor = Load("Foliage_Impostor.glsl");
        EXPECT_EQ(CountOutsideComments(impostor.Fragment, "layout(location = 2) out vec2 o_ViewNormal;"), 1);
        EXPECT_EQ(CountOutsideComments(impostor.Fragment, "o_ViewNormal = oloForwardViewNormalOutput(u_View, N);"), 1);
    }

    // After a discard, texture()'s mip level is undefined where a lane of the quad has
    // left (glsl-shaders.md rule 31), and this sample decides the leaf's cutout. The LOD
    // hand-over dither discards inside quads, so the sample comes before it.
    TEST(FoliageDepthNormalPrepassShader, TheCutoutIsSampledBeforeTheFirstDiscard)
    {
        const std::string sources[] = {
            Load("Foliage_Instance.glsl").Fragment,
            Load("Foliage_Instance_GBuffer.glsl").Fragment,
            SH::ReadWholeFile(SH::ResolveShaderRoot() / "include" / "FoliageDepthFragmentStage.glsl"),
        };
        for (const std::string& source : sources)
        {
            const std::string code = StripComments(source);
            SCOPED_TRACE(code.substr(0, 200));
            const sizet firstDiscard = code.find("discard;");
            ASSERT_NE(firstDiscard, std::string::npos);
            EXPECT_EQ(CountOutsideComments(code, "texture(u_DiffuseTexture"), 1);
            EXPECT_LT(code.find("texture(u_DiffuseTexture"), firstDiscard) << "the cutout is sampled after a discard";
        }
    }

    TEST(FoliageDepthNormalPrepassShader, TheLeafFrameTakesItsDerivativesBeforeTheFirstDiscard)
    {
        for (const char* shader : { "Foliage_Instance.glsl", "Foliage_Instance_GBuffer.glsl" })
        {
            SCOPED_TRACE(shader);
            const std::string code = StripComments(Load(shader).Fragment);
            const sizet firstDiscard = code.find("discard;");
            ASSERT_NE(firstDiscard, std::string::npos);
            EXPECT_EQ(CountOutsideComments(code, "= oloFoliageDerivatives("), 1);
            EXPECT_LT(code.find("= oloFoliageDerivatives("), firstDiscard) << "the leaf's frame is taken after a discard";
        }
        // The one place the surface takes a derivative is the function above.
        const std::string surface = StripComments(SH::ReadWholeFile(SH::ResolveShaderRoot() / "include" / "FoliageSurface.glsl"));
        EXPECT_EQ(CountOutsideComments(surface, "dFdx("), 2);
        EXPECT_EQ(CountOutsideComments(surface, "dFdy("), 2);
        EXPECT_EQ(CountOutsideComments(surface, "texture("), 0) << "a leaf map picks its mip level after a discard";
        EXPECT_EQ(CountOutsideComments(surface, ", derivatives.UVDx, derivatives.UVDy)"), 3) << "the normal, roughness and thickness maps";
    }

    TEST(FoliageDepthNormalPrepassShader, EachTwinWritesOnlyTheViewNormal)
    {
        for (const Twin& twin : kTwins)
        {
            SCOPED_TRACE(twin.Prepass);
            const Stages prepass = Load(twin.Prepass);
            ASSERT_FALSE(prepass.Fragment.empty());
            EXPECT_EQ(CountOutsideComments(prepass.Fragment, ") out "), 1) << "the twin declares more than one output";
            EXPECT_EQ(CountOutsideComments(prepass.Fragment, "layout(location = 2) out vec2 o_ViewNormal;"), 1)
                << "the twin's one output is not scene attachment 2's view normal";
            EXPECT_EQ(CountOutsideComments(prepass.Fragment, "o_ViewNormal = oloForwardViewNormalOutput(u_View,"), 1)
                << "the twin does not encode through include/ViewNormalOutput.glsl";
        }
    }
} // namespace OloEngine::Tests
