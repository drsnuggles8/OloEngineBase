#include "OloEnginePCH.h"

// OLO_TEST_LAYER: shaderpipe
// =============================================================================
// GroomAmbientDepthParityTest.cpp — pins GroomAmbientDepth's C++ code layout,
// gate and blend against the REAL COMPILED include/GroomAmbientDepth.glsl
// (issue #1815).
//
// THE CONTRACT THIS FILE DEFENDS
// -------------------------------
// The cook packs each point's ambient depth into a u16 (GroomAmbientDepth::
// Pack); the strand stream carries it as a float lane and the vertex stage
// unpacks it (oloGroomAmbientDepthUnpack). The fragment stage gates the cooked
// depth against the coat volume's march step (oloGroomAmbientDepthGate) and
// blends it with the march (oloGroomAmbientDepthBlend). Each has a hand-written
// twin on the other side of the language boundary, and the CPU contract tests
// (GroomAmbientDepthTest) hold only the C++ ones.
//
// So: render GroomAmbientDepthParityProbe.glsl, which calls the production
// helpers directly, over every code, read it back, and evaluate the twins on
// the identical grid.
//
// A TOLERANCE, NOT EXACT EQUALITY. The decode is a log and an exp2, which the
// two sides round differently; the bars below are relative 1e-5, far under one
// code step (0.4% of a transmittance, 4.4% of a length), so a slipped constant
// or a swapped byte fails by orders of magnitude.
//
// SKIPs cleanly without a GL 4.6 context, like every other GPU test here.
// =============================================================================

#include "PropertyTests/RenderPropertyTest.h"

#define GLFW_INCLUDE_NONE
#include <glad/gl.h>

#include <gtest/gtest.h>

#include "OloEngine/Core/Base.h"
#include "OloEngine/Groom/GroomAmbientDepth.h"
#include "OloEngine/Renderer/Debug/GLStateGuard.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/Shader.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        // Every tau code by every resolve-length code.
        constexpr u32 kWidth = 256;
        constexpr u32 kHeight = 128; // every resolve-length code, and row 0

        struct AmbientDepthProbeHarness
        {
            Ref<Framebuffer> m_OutputFB;
            Ref<Shader> m_Shader;
            FullscreenPass m_Pass;

            AmbientDepthProbeHarness()
            {
                FramebufferSpecification spec{};
                spec.Width = kWidth;
                spec.Height = kHeight;
                // RGBA32F: a half-float readback would round a decoded length
                // by more than the bar it is held to.
                spec.Attachments = { FramebufferTextureFormat::RGBA32F, FramebufferTextureFormat::RGBA32F };
                m_OutputFB = Framebuffer::Create(spec);
                m_Shader = Shader::Create("assets/shaders/tests/GroomAmbientDepthParityProbe.glsl");
            }

            void Draw()
            {
                GLStateGuard guard("GroomAmbientDepthParity::Draw", GLStateGuard::Policy::Restore);
                m_OutputFB->Bind();
                ::glViewport(0, 0, static_cast<GLsizei>(kWidth), static_cast<GLsizei>(kHeight));
                ::glDisable(GL_BLEND);
                ::glDisable(GL_DEPTH_TEST);
                ::glDisable(GL_CULL_FACE);
                m_Shader->Bind();
                m_Pass.Draw(0);
                ::glFinish();
                m_OutputFB->Unbind();
            }

            void ReadOutput(std::vector<f32>& out) const
            {
                ReadbackRgbaFloat(m_OutputFB->GetColorAttachmentHandle(0), kWidth, kHeight, out);
            }

            // Attachment 1: the far tau and its blend.
            void ReadFar(std::vector<f32>& out) const
            {
                ReadbackRgbaFloat(m_OutputFB->GetColorAttachmentHandle(1), kWidth, kHeight, out);
            }
        };

        // The probe's parameterisation, restated: it must match
        // GroomAmbientDepthParityProbe.glsl exactly.
        [[nodiscard]] f32 ProbeMarchStep(u32 x)
        {
            return 1.0e-3f * std::exp2(static_cast<f32>(x) / 24.0f);
        }

        [[nodiscard]] f32 ProbeWidthScale(u32 y)
        {
            return 0.5f + (static_cast<f32>(y % 4u) * 0.5f);
        }

        // The code at texel (x, y): tau code x, length code y (row 0 is an
        // exponent of 64, "not cooked"), and far-tau codes that take every
        // value on every row. Laid out as GroomAmbientDepth::Pack lays it out.
        [[nodiscard]] GroomAmbientDepth::Code ProbeCode(u32 x, u32 y)
        {
            const u32 farCode = ((x * 5u) + (y * 3u)) % 256u;
            const u32 farToBodyCode = ((x * 7u) + (y * 11u)) % 128u;
            return x | (farCode << 8u) | (farToBodyCode << 16u) | ((GroomAmbientDepth::kLaneExponentBias + y) << 23u);
        }

        [[nodiscard]] bool Near(f32 actual, f32 expected, f32 relative, f32 absolute)
        {
            return std::abs(actual - expected) <= std::max(absolute, relative * std::abs(expected));
        }
    } // namespace

    TEST(GroomAmbientDepthParity, TheCompiledShaderUnpacksEveryCodeAsTheCookPackedIt)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        AmbientDepthProbeHarness harness;
        harness.Draw();
        std::vector<f32> pixels;
        harness.ReadOutput(pixels);
        ASSERT_EQ(pixels.size(), static_cast<sizet>(kWidth) * kHeight * 4u);
        std::vector<f32> farPixels;
        harness.ReadFar(farPixels);
        ASSERT_EQ(farPixels.size(), pixels.size());

        u32 mismatches = 0;
        std::array<bool, 256> farCodeSeen{};
        std::array<bool, 128> farToBodyCodeSeen{};
        for (u32 y = 0; y < kHeight; ++y)
        {
            for (u32 x = 0; x < kWidth; ++x)
            {
                const sizet i = (static_cast<sizet>(y) * kWidth + x) * 4u;
                const GroomAmbientDepth::Code code = ProbeCode(x, y);
                farCodeSeen[(code >> 8u) & 0xFFu] = true;
                farToBodyCodeSeen[(code >> 16u) & 0x7Fu] = true;
                // The probe's codes are the cook's: what Pack would lay out
                // from the decoded fields is the code again.
                if (y > 0u)
                {
                    ASSERT_TRUE(GroomAmbientDepth::IsCooked(code)) << x << ", " << y;
                    ASSERT_EQ(GroomAmbientDepth::Pack(GroomAmbientDepth::Tau(code), GroomAmbientDepth::ResolveLength(code),
                                                      GroomAmbientDepth::FarTau(code),
                                                      GroomAmbientDepth::FarTauToBody(code)),
                              code)
                        << x << ", " << y;
                }
                const f32 tau = GroomAmbientDepth::Tau(code);
                const f32 length = GroomAmbientDepth::ResolveLength(code);
                const f32 farTau = GroomAmbientDepth::FarTau(code);
                const f32 farToBody = GroomAmbientDepth::FarTauToBody(code);
                if ((!Near(pixels[i], tau, 1.0e-5f, 1.0e-6f) || !Near(pixels[i + 1], length, 1.0e-5f, 1.0e-9f) ||
                     !Near(farPixels[i], farTau, 1.0e-5f, 1.0e-6f) ||
                     !Near(farPixels[i + 1], farToBody, 1.0e-5f, 1.0e-6f)) &&
                    mismatches++ < 8u)
                {
                    ADD_FAILURE() << "code " << std::hex << code << std::dec << " (tau code " << x << ", length code "
                                  << y << "): shader unpacks (" << pixels[i] << ", " << pixels[i + 1] << ", "
                                  << farPixels[i] << ", " << farPixels[i + 1] << "), the cook packed (" << tau << ", "
                                  << length << ", " << farTau << ", " << farToBody << ")";
                }
            }
        }
        EXPECT_TRUE(std::all_of(farCodeSeen.begin(), farCodeSeen.end(), [](bool seen)
                                { return seen; }))
            << "the probe does not carry every far-tau code";
        EXPECT_TRUE(std::all_of(farToBodyCodeSeen.begin(), farToBodyCodeSeen.end(), [](bool seen)
                                { return seen; }))
            << "the probe does not carry every far-tau-to-the-body code";
        EXPECT_EQ(mismatches, 0u) << mismatches << " of " << (kWidth * kHeight)
                                  << " codes decode differently in the shader: the coat shadows the sky by a depth "
                                     "the cook did not measure";

        // Row 0 is "not cooked" whatever its other fields: no depth, no length.
        for (u32 x = 0; x < kWidth; ++x)
        {
            const sizet i = static_cast<sizet>(x) * 4u;
            ASSERT_FALSE(GroomAmbientDepth::IsCooked(ProbeCode(x, 0u)));
            EXPECT_EQ(pixels[i], 0.0f) << x;
            EXPECT_EQ(pixels[i + 1], 0.0f) << x;
            EXPECT_EQ(farPixels[i], 0.0f) << x;
            EXPECT_EQ(farPixels[i + 1], 0.0f) << x;
            EXPECT_EQ(pixels[i + 2], 0.0f) << "a point that is not cooked opened the gate at x = " << x;
        }
    }

    TEST(GroomAmbientDepthParity, TheCompiledGateAndBlendMatchTheCppTwins)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        AmbientDepthProbeHarness harness;
        harness.Draw();
        std::vector<f32> pixels;
        harness.ReadOutput(pixels);
        ASSERT_EQ(pixels.size(), static_cast<sizet>(kWidth) * kHeight * 4u);
        std::vector<f32> farPixels;
        harness.ReadFar(farPixels);
        ASSERT_EQ(farPixels.size(), pixels.size());

        u32 mismatches = 0;
        u32 closed = 0;
        u32 ramping = 0;
        u32 open = 0;
        for (u32 y = 0; y < kHeight; ++y)
        {
            for (u32 x = 0; x < kWidth; ++x)
            {
                const sizet i = (static_cast<sizet>(y) * kWidth + x) * 4u;
                const GroomAmbientDepth::Code code = ProbeCode(x, y);
                const f32 gate = GroomAmbientDepth::Gate(ProbeMarchStep(x), GroomAmbientDepth::ResolveLength(code));
                const f32 blend = GroomAmbientDepth::BlendTau(static_cast<f32>(x) / 64.0f, GroomAmbientDepth::Tau(code),
                                                              ProbeWidthScale(y), gate);
                const f32 farBlend = GroomAmbientDepth::BlendTau(static_cast<f32>(x) / 64.0f,
                                                                 GroomAmbientDepth::FarTau(code), ProbeWidthScale(y), gate);
                const f32 farToBodyBlend =
                    GroomAmbientDepth::BlendTau(static_cast<f32>(x) / 64.0f, GroomAmbientDepth::FarTauToBody(code),
                                                ProbeWidthScale(y), gate);
                // The ramp's slope is 1 / length in step, so a relative error of
                // 1e-5 in either is 2e-5 of the ratio at its knees.
                if ((!Near(pixels[i + 2], gate, 0.0f, 1.0e-4f) || !Near(pixels[i + 3], blend, 1.0e-4f, 1.0e-4f) ||
                     !Near(farPixels[i + 2], farBlend, 1.0e-4f, 1.0e-4f) ||
                     !Near(farPixels[i + 3], farToBodyBlend, 1.0e-4f, 1.0e-4f)) &&
                    mismatches++ < 8u)
                {
                    ADD_FAILURE() << "code " << std::hex << code << std::dec << " at march step " << ProbeMarchStep(x)
                                  << ": shader gate " << pixels[i + 2] << " blend " << pixels[i + 3] << " far blends "
                                  << farPixels[i + 2] << " / " << farPixels[i + 3] << ", C++ gate " << gate << " blend "
                                  << blend << " far blends " << farBlend << " / " << farToBodyBlend;
                }
                closed += gate <= 0.0f ? 1u : 0u;
                open += gate >= 1.0f ? 1u : 0u;
                ramping += gate > 0.0f && gate < 1.0f ? 1u : 0u;
            }
        }
        EXPECT_EQ(mismatches, 0u) << mismatches << " texels disagree on the gate or the blend";

        // A grid that never crossed the ramp would hold the two clamps and
        // nothing between them, which is the part a mirrored formula gets wrong.
        EXPECT_GT(closed, 1000u) << "the probe hardly closes the gate";
        EXPECT_GT(open, 1000u) << "the probe hardly opens the gate";
        EXPECT_GT(ramping, 1000u) << "the probe hardly evaluates the ramp";
    }
} // namespace OloEngine::Tests
