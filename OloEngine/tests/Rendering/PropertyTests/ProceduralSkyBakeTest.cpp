// =============================================================================
// ProceduralSkyBakeTest.cpp
//
// End-to-end GPU coverage for the computed sky's bake (AtmosphereSky::Generate)
// and for the presenter that repaints it (TimeOfDaySky, issues #1993, #2190).
// The light itself is pinned on the processor by ClearAirTest and
// AtmosphereSkyMathTest; this suite verifies the *GPU half*:
//
//   - AtmosphereSky.glsl paints, texel by texel, what the processor computes.
//   - The result is non-black (the shader didn't silently emit zeros —
//     the classic "wrong UBO binding / unbound sampler" regression).
//   - The IBL pipeline (irradiance / prefilter / BRDF LUT) ran on the
//     baked cubemap, so the sky lights PBR materials exactly like a file-based
//     environment map.
//   - A picture painted face by face over several frames is the one painted whole.
//   - A sky that does not change draws nothing, and one that changes slowly
//     draws a fraction of its faces.
//   - Picture and ambient light follow a change of weather, clock or no clock.
//
// Requires a GL 4.6 context; SKIP'd on headless CI via RendererAttachedTest.
//
// Classification: L8 / integration (full Renderer3D bring-up + GPU bake +
// cubemap readback through the SH projection used by the IBL path).
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"

#include <gtest/gtest.h>

#include "TestRenderBackend.h"
#include "OloEngine/Renderer/AtmosphereSky.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/TimeOfDaySky.h"
#include "OloEngine/Renderer/EnvironmentMap.h"
#include "OloEngine/Renderer/IBLPrecompute.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/SkyCubemapBake.h"
#include "OloEngine/Renderer/SphericalHarmonics.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Renderer/TextureCubemap.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "Platform/OpenGL/OpenGLUtilities.h"

#include <glad/gl.h>
#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <iostream>
#include <utility>
#include <vector>

namespace OloEngine::Tests
{
    // Reuses RendererAttachedTest only for its one-time Renderer::Init (which
    // loads AtmosphereSky.glsl into the shader library). We don't need the
    // per-test scene, so BuildScene is a no-op.
    //
    // The suite runs in the --olo-rhi=vulkan process too: the bakes go through
    // RenderCommand and the results are read back by the textures' own
    // GetFaceData / GetData. Each bake is issued inside RunInFrame, because
    // work recorded outside the Vulkan frame bracket is dropped.
    class ProceduralSkyBakeTest : public RendererAttachedTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override {}

        Ref<EnvironmentMap> Generate(const AtmosphereSkyParameters& params, u32 resolution)
        {
            Ref<EnvironmentMap> envMap;
            RunInFrame([&envMap, &params, resolution]()
                       { envMap = AtmosphereSky::Generate(params, resolution); });
            return envMap;
        }
    };

    TEST_F(ProceduralSkyBakeTest, GeneratesNonBlackEnvironmentMapWithIBL)
    {
        AtmosphereSkyParameters params;
        params.SunDirection = glm::normalize(glm::vec3(0.3f, 0.7f, 0.4f));
        params.Air.Haze = ClearAir::HazeFromTurbidity(3.0f);

        // Small cubemap keeps the bake + IBL convolution fast in CI.
        auto envMap = Generate(params, 64);

        ASSERT_TRUE(envMap) << "AtmosphereSky::Generate returned null — shader "
                               "missing or bake failed.";
        ASSERT_TRUE(envMap->GetEnvironmentMap()) << "No sky cubemap produced.";
        EXPECT_TRUE(envMap->HasIBL())
            << "IBL textures (irradiance / prefilter / BRDF) were not generated — "
               "PBR materials would get no ambient from the procedural sky.";

        // Project the baked cubemap to SH. The L00 (DC) coefficient is the
        // average radiance over the sphere; a non-black sky must have a
        // positive-magnitude DC term on at least one channel.
        const SHCoefficients sh = IBLPrecompute::ProjectCubemapToSH(envMap->GetEnvironmentMap());
        const glm::vec3 dc = sh.Coefficients[0];
        const f32 dcMagnitude = dc.r + dc.g + dc.b;
        EXPECT_GT(dcMagnitude, 0.0f)
            << "Baked sky cubemap is black — the shader likely emitted zeros "
               "(check the AtmosphereSkyUBO binding at slot 52).";

        // Upper bound: the average radiance must stay in a sane linear-HDR
        // range. A sky in the hundreds crushes the whole scene to white through
        // the tonemapper and drags the ambient light white with it. A sun of
        // strength 3 makes a sky of about 0.2 a channel.
        EXPECT_LT(dcMagnitude, 30.0f)
            << "Baked sky is far too bright — exposure / luminance scaling "
               "regressed; the scene will tonemap to solid white.";

        // All channels finite (no NaN leaking from a table).
        EXPECT_TRUE(std::isfinite(dc.r) && std::isfinite(dc.g) && std::isfinite(dc.b));

        // CRITICAL: the irradiance map is what actually lights scene objects
        // (diffuse ambient). The skybox cubemap above can look correct while a
        // stale/over-bright irradiance map blows every surface to white — that
        // was the exact bug behind the "white objects, correct sky" report
        // (the IBL disk cache served stale textures because its key ignored the
        // sky parameters). Assert the irradiance map sits in a displayable
        // range, not the hundreds.
        ASSERT_TRUE(envMap->GetIrradianceMap()) << "No irradiance map generated.";
        const SHCoefficients irrSH = IBLPrecompute::ProjectCubemapToSH(envMap->GetIrradianceMap());
        const glm::vec3 irrDC = irrSH.Coefficients[0];
        const f32 irrMag = irrDC.r + irrDC.g + irrDC.b;
        EXPECT_GT(irrMag, 0.0f) << "Irradiance map is black — objects get no sky ambient.";
        EXPECT_LT(irrMag, 30.0f)
            << "Irradiance map is far too bright — IBL-lit objects will tonemap "
               "to white even when the skybox looks correct (stale-cache / "
               "over-bright-bake regression).";
    }

    TEST_F(ProceduralSkyBakeTest, CubemapReadbackToleratesLeakedGLError)
    {
        // Regression for the cross-suite flake: an earlier test left a pending GL
        // error in the context (a shadow pass's GL_INVALID_OPERATION). When
        // IBLPrecompute::ProjectCubemapToSH read the baked cubemap,
        // OpenGLTextureCubemap::GetFaceData checked glGetError() *without* first
        // draining that stale error, misattributed it to its own readback, and
        // returned false — so the SH projection saw a spurious all-black cubemap
        // (dcMagnitude == 0) even though the bake was fine. It "self-healed" after
        // one read because GetFaceData's own glGetError() consumed the leaked
        // error, which is why only the first sky read in the suite ever failed.
        //
        // Reproduce deterministically: bake a known-good sky, leak a GL error,
        // then read it back. The readback must drain the stale error and still
        // return the real (non-black) radiance.
        if (TestRenderBackend::IsVulkanProcess())
        {
            GTEST_SKIP() << "GL-only by nature: the fault is a pending glGetError() value, which Vulkan does not have";
        }
        AtmosphereSkyParameters params;
        params.SunDirection = glm::normalize(glm::vec3(0.3f, 0.7f, 0.4f));
        params.Air.Haze = ClearAir::HazeFromTurbidity(3.0f);

        auto envMap = Generate(params, 64);
        ASSERT_TRUE(envMap && envMap->GetEnvironmentMap()) << "sky bake failed";

        // Leak a pending GL error, simulating an unrelated earlier operation.
        // GL_FLOAT is not a valid glEnable capability → GL_INVALID_ENUM. Do NOT
        // call glGetError() afterward — that would clear the very error the
        // readback must now tolerate.
        glEnable(GL_FLOAT);

        const SHCoefficients sh = IBLPrecompute::ProjectCubemapToSH(envMap->GetEnvironmentMap());

        // Scrub any residual error so this test leaks nothing onward (bounded
        // helper — no hand-rolled unbounded drain loop).
        Utils::DrainGLErrors();

        const glm::vec3 dc = sh.Coefficients[0];
        EXPECT_GT(dc.r + dc.g + dc.b, 0.0f)
            << "a leaked GL error was misattributed to the cubemap readback — "
               "OpenGLTextureCubemap::GetFaceData must drain stale errors before "
               "its own glGetError() check";
    }

    // The bake draws a cube from the inside, three more through the IBL
    // convolution and a fullscreen triangle for the BRDF table, all outside the
    // render graph. None of them may draw with the fixed-function state its
    // caller happened to leave: a capture that ended with back-face culling on
    // took the sky's light off every coat drawn afterwards (#1352).
    TEST_F(ProceduralSkyBakeTest, TheBakeIsTheSameUnderWhateverStateItIsCalledWith)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        AtmosphereSkyParameters params;
        params.SunDirection = glm::normalize(glm::vec3(0.3f, 0.7f, 0.4f));
        params.Air.Haze = ClearAir::HazeFromTurbidity(3.0f);

        struct Baked
        {
            f32 Sky = 0.0f;
            f32 Irradiance = 0.0f;
            f32 Prefilter = 0.0f;
            f64 BrdfLut = 0.0;
        };
        const auto sum = [](const glm::vec3& v)
        { return v.r + v.g + v.b; };
        // The caller's state is set inside the frame the bake is issued in, and
        // what the case changed is put back before that frame ends: the next
        // case, and the next suite, start from the state this test found.
        const auto bake = [&](const char* label, const std::function<void()>& callerState) -> Baked
        {
            Baked out;
            Ref<EnvironmentMap> envMap;
            RunInFrame([&envMap, &params, &callerState]()
                       {
                           const bool culling = RenderCommand::IsCullingEnabled();
                           const bool depthTest = RenderCommand::IsDepthTestEnabled();
                           const bool blend = RenderCommand::IsBlendEnabled();
                           RenderCommand::DisableCulling();
                           RenderCommand::SetDepthTest(false);
                           RenderCommand::SetBlendState(false);
                           callerState();

                           envMap = AtmosphereSky::Generate(params, 64);

                           RenderCommand::BackCull();
                           if (culling)
                           {
                               RenderCommand::EnableCulling();
                           }
                           else
                           {
                               RenderCommand::DisableCulling();
                           }
                           RenderCommand::SetColorMask(true, true, true, true);
                           RenderCommand::SetDepthMask(true);
                           RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
                           RenderCommand::SetDepthTest(depthTest);
                           // The blend func cannot be asked for, and the two
                           // backends start with different ones: OpenGL's
                           // Init sets (SrcAlpha, OneMinusSrcAlpha), Vulkan's
                           // recorded state starts at (One, Zero).
                           if (TestRenderBackend::IsVulkanProcess())
                           {
                               RenderCommand::SetBlendFunc(RHI::BlendFactor::One, RHI::BlendFactor::Zero);
                           }
                           else
                           {
                               RenderCommand::SetBlendFunc(RHI::BlendFactor::SrcAlpha, RHI::BlendFactor::OneMinusSrcAlpha);
                           }
                           RenderCommand::SetBlendState(blend); });
            if (!envMap || !envMap->GetEnvironmentMap() || !envMap->GetIrradianceMap() || !envMap->GetPrefilterMap() || !envMap->GetBRDFLutMap())
            {
                ADD_FAILURE() << label << ": the bake produced no complete environment";
                return out;
            }
            out.Sky = sum(IBLPrecompute::ProjectCubemapToSH(envMap->GetEnvironmentMap()).Coefficients[0]);
            out.Irradiance = sum(IBLPrecompute::ProjectCubemapToSH(envMap->GetIrradianceMap()).Coefficients[0]);
            out.Prefilter = sum(IBLPrecompute::ProjectCubemapToSH(envMap->GetPrefilterMap()).Coefficients[0]);
            TArray64<u8> lut;
            if (envMap->GetBRDFLutMap()->GetData(lut))
            {
                const sizet floats = static_cast<sizet>(lut.Num()) / sizeof(f32);
                for (sizet i = 0; i < floats; ++i)
                {
                    f32 value = 0.0f;
                    std::memcpy(&value, lut.GetData() + i * sizeof(f32), sizeof(f32));
                    out.BrdfLut += static_cast<f64>(value);
                }
            }
            std::cout << "[ProceduralSkyBake] " << (TestRenderBackend::IsVulkanProcess() ? "Vulkan" : "GL") << ", " << label << ": sky "
                      << out.Sky << ", irradiance " << out.Irradiance << ", prefilter " << out.Prefilter << ", BRDF table sum "
                      << out.BrdfLut << "\n";
            return out;
        };

        const Baked plain = bake("culling off, depth test off, blend off", []() {});
        ASSERT_GT(plain.Sky, 0.0f);
        ASSERT_GT(plain.Irradiance, 0.0f);
        ASSERT_GT(plain.Prefilter, 0.0f);
        ASSERT_GT(plain.BrdfLut, 0.0);

        const auto expectSame = [&plain](const Baked& other, const char* label)
        {
            EXPECT_NEAR(other.Sky, plain.Sky, plain.Sky * 1e-4f) << label << ": the sky cube";
            EXPECT_NEAR(other.Irradiance, plain.Irradiance, plain.Irradiance * 1e-4f) << label << ": the irradiance cube";
            EXPECT_NEAR(other.Prefilter, plain.Prefilter, plain.Prefilter * 1e-4f) << label << ": the prefiltered cube";
            EXPECT_NEAR(other.BrdfLut, plain.BrdfLut, plain.BrdfLut * 1e-4) << label << ": the BRDF table";
        };

        expectSame(bake("closed colour writes", []()
                        { RenderCommand::SetColorMask(false, false, false, false); }),
                   "closed colour writes");
        expectSame(bake("back-face culling", []()
                        {
                            RenderCommand::EnableCulling();
                            RenderCommand::BackCull(); }),
                   "back-face culling");
        expectSame(bake("front-face culling", []()
                        {
                            RenderCommand::EnableCulling();
                            RenderCommand::FrontCull(); }),
                   "front-face culling");
        expectSame(bake("depth test on, depth write off", []()
                        {
                            RenderCommand::SetDepthTest(true);
                            RenderCommand::SetDepthMask(false); }),
                   "depth test on, depth write off");
        expectSame(bake("depth test on, func greater", []()
                        {
                            RenderCommand::SetDepthTest(true);
                            RenderCommand::SetDepthFunc(RHI::CompareOp::Greater); }),
                   "depth test on, func greater");
        expectSame(bake("additive blend", []()
                        {
                            RenderCommand::SetBlendState(true);
                            RenderCommand::SetBlendFunc(RHI::BlendFactor::One, RHI::BlendFactor::One); }),
                   "additive blend");
    }
    // ---------- The time-of-day sky blend (issue #1993) ----------

    namespace
    {
        // A cubemap whose every face at level m is colour * (m + 1): one colour
        // per level, so a blend that reads the wrong level shows.
        Ref<TextureCubemap> SolidCubemap(u32 size, const glm::vec4& colour)
        {
            CubemapSpecification spec;
            spec.Width = size;
            spec.Height = size;
            spec.Format = ImageFormat::RGBA32F;
            spec.GenerateMips = true;
            Ref<TextureCubemap> cubemap = TextureCubemap::Create(spec);
            if (!cubemap)
                return nullptr;
            for (u32 mip = 0; mip < cubemap->GetMipLevelCount(); ++mip)
            {
                const u32 side = std::max(size >> mip, 1u);
                const glm::vec4 levelColour(glm::vec3(colour) * static_cast<f32>(mip + 1), colour.a);
                std::vector<glm::vec4> texels(static_cast<sizet>(side) * side, levelColour);
                for (u32 face = 0; face < 6; ++face)
                    (void)cubemap->SetFaceDataMip(face, mip, texels.data(), static_cast<u32>(texels.size() * sizeof(glm::vec4)));
            }
            return cubemap;
        }

        // The mean RGB of one face at one level, read back as RGBA32F.
        glm::vec3 FaceMean(const Ref<TextureCubemap>& cubemap, u32 face, u32 mip)
        {
            TArray64<u8> bytes;
            if (!cubemap->GetFaceData(face, bytes, mip) || bytes.Num() < static_cast<i64>(sizeof(glm::vec4)))
                return glm::vec3(-1.0f);
            const sizet count = static_cast<sizet>(bytes.Num()) / sizeof(glm::vec4);
            glm::dvec3 sum(0.0);
            for (sizet i = 0; i < count; ++i)
            {
                glm::vec4 texel;
                std::memcpy(&texel, bytes.GetData() + i * sizeof(glm::vec4), sizeof(glm::vec4));
                sum += glm::dvec3(texel);
            }
            return glm::vec3(sum / static_cast<f64>(count));
        }
    } // namespace

    // The blend the time-of-day sky runs between its keyframes writes
    // mix(from, to, f) on every face of every level it is asked for: the
    // prefilter map's roughness levels must blend like its base level.
    TEST_F(ProceduralSkyBakeTest, BlendCubemapsWritesTheMixOfItsSourcesOnEveryFaceAndLevel)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        constexpr u32 kSide = 32;
        constexpr u32 kLevels = 3;
        const glm::vec4 red(2.0f, 0.0f, 0.0f, 1.0f);
        const glm::vec4 blue(0.0f, 0.0f, 4.0f, 1.0f);
        Ref<TextureCubemap> from;
        Ref<TextureCubemap> to;
        Ref<TextureCubemap> target;
        bool blended = false;
        IBLPrecompute::CubemapBlendTargets targets;
        RunInFrame([&]()
                   {
            from = SolidCubemap(kSide, red);
            to = SolidCubemap(kSide, blue);
            target = SolidCubemap(kSide, glm::vec4(0.0f));
            if (from && to && target)
                blended = IBLPrecompute::BlendCubemaps(from, to, 0.25f, target, kLevels, Renderer3D::GetShaderLibrary(), targets); });
        ASSERT_TRUE(from && to && target);
        ASSERT_TRUE(blended) << "the CubemapBlend shader or a framebuffer was missing";

        // mix(red, blue, 0.25) at level m: (1.5 red, 1.0 blue) * (m + 1). Each
        // level is drawn with its own parameters, so a parameter block the
        // backend does not version per draw would show here as one level's
        // value on every level.
        for (u32 mip = 0; mip < kLevels; ++mip)
        {
            const glm::vec3 expected = glm::vec3(1.5f, 0.0f, 1.0f) * static_cast<f32>(mip + 1);
            for (u32 face = 0; face < 6; ++face)
            {
                const glm::vec3 mean = FaceMean(target, face, mip);
                EXPECT_NEAR(mean.r, expected.r, 1e-3f) << "face " << face << " level " << mip;
                EXPECT_NEAR(mean.g, expected.g, 1e-3f) << "face " << face << " level " << mip;
                EXPECT_NEAR(mean.b, expected.b, 1e-3f) << "face " << face << " level " << mip;
            }
        }
        // A level past the ones asked for is left as it was.
        EXPECT_NEAR(FaceMean(target, 0, kLevels).r, 0.0f, 1e-6f);
    }

    // On a keyframe the time-of-day sky presents that bake unchanged; between
    // two it presents its own maps, whose irradiance lies between the
    // keyframes'.
    TEST_F(ProceduralSkyBakeTest, TimeOfDaySkyShowsAKeyframeAsItIsAndBlendsBetweenTwo)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto parametersAt = [](f64 hours)
        {
            // A sun that sets through the span: from 10 degrees up to 10 below.
            const f32 elevation = glm::radians(10.0f - 20.0f * static_cast<f32>(hours - 100.0));
            AtmosphereSkyParameters ap;
            ap.SunDirection = glm::normalize(glm::vec3(std::cos(elevation), std::sin(elevation), 0.0f));
            ap.NightBlendFactor = std::clamp(static_cast<f32>(hours - 100.0), 0.0f, 1.0f);
            return ap;
        };
        Ref<TimeOfDaySky> sky = Ref<TimeOfDaySky>::Create();
        TimeOfDaySky::Frame frame;
        frame.MinSpanHours = 1.0;
        frame.InputsHash = 9;
        frame.Resolution = 32;

        Ref<EnvironmentMap> first;
        frame.ClockHours = 100.0;
        frame.RealSeconds = 0.0;
        RunInFrame([&]()
                   { first = sky->Present(frame, parametersAt); });
        ASSERT_TRUE(first && first->HasIBL());
        EXPECT_EQ(sky->GetBakeCount(), 1u);

        // A step forward: the schedule bakes the later keyframe a span ahead.
        Ref<EnvironmentMap> between;
        frame.ClockHours = 100.25;
        frame.RealSeconds = 1.0;
        RunInFrame([&]()
                   { between = sky->Present(frame, parametersAt); });
        ASSERT_TRUE(between && between->HasIBL());
        EXPECT_EQ(sky->GetBakeCount(), 2u);
        EXPECT_NE(between.Raw(), first.Raw()) << "between keyframes the sky presents its blend, not a bake";
        const f32 factor = sky->GetSchedule().BlendFactor();
        EXPECT_GT(factor, 0.0f);
        EXPECT_LT(factor, 1.0f);

        // The later keyframe, baked on its own, bounds the blend from the other side.
        Ref<EnvironmentMap> later;
        RunInFrame([&]()
                   { later = AtmosphereSky::Generate(parametersAt(sky->GetSchedule().LaterHours()), 32); });
        ASSERT_TRUE(later && later->HasIBL());
        const glm::vec3 a = FaceMean(first->GetIrradianceMap(), 2, 0); // +Y, the sky-facing face
        const glm::vec3 b = FaceMean(later->GetIrradianceMap(), 2, 0);
        const glm::vec3 m = FaceMean(between->GetIrradianceMap(), 2, 0);
        for (int c = 0; c < 3; ++c)
        {
            const f32 expected = a[c] + (b[c] - a[c]) * factor;
            EXPECT_NEAR(m[c], expected, 1e-3f + 1e-3f * std::abs(expected)) << "channel " << c;
        }
        EXPECT_GT(std::abs(a.b - b.b), 1e-3f) << "the keyframes differ, or the blend proves nothing";
    }
    // While the clock runs, the keyframe after the later one is prepared over
    // three frames (sky, irradiance, prefilter), and the frame that passes the
    // later keyframe adopts it without baking.
    TEST_F(ProceduralSkyBakeTest, TimeOfDaySkyPreparesTheNextKeyframeAheadAndAdoptsItWithoutABake)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto parametersAt = [](f64 hours)
        {
            const f32 elevation = glm::radians(20.0f - 10.0f * static_cast<f32>(hours - 100.0));
            AtmosphereSkyParameters ap;
            ap.SunDirection = glm::normalize(glm::vec3(std::cos(elevation), std::sin(elevation), 0.0f));
            return ap;
        };
        Ref<TimeOfDaySky> sky = Ref<TimeOfDaySky>::Create();
        TimeOfDaySky::Frame frame;
        frame.MinSpanHours = 0.25;
        frame.InputsHash = 11;
        frame.Resolution = 32;
        const auto present = [&](f64 clock, f64 real)
        {
            frame.ClockHours = clock;
            frame.RealSeconds = real;
            Ref<EnvironmentMap> shown;
            RunInFrame([&]()
                       { shown = sky->Present(frame, parametersAt); });
            return shown;
        };

        // A clock at a quarter game hour per real second, 10 frames a second.
        ASSERT_TRUE(present(100.0, 0.0));   // restart
        ASSERT_TRUE(present(100.025, 0.1)); // extend: the later keyframe a span ahead
        const u64 bakesAfterExtend = sky->GetBakeCount();
        for (u32 i = 2; i < 6; ++i)
            ASSERT_TRUE(present(100.0 + 0.025 * i, 0.1 * i));
        EXPECT_EQ(sky->GetPreparedCount(), 1u) << "three stages, three frames";
        EXPECT_EQ(sky->GetBakeCount(), bakesAfterExtend + 1u);

        // Past the later keyframe: the prepared one becomes the later keyframe.
        const f64 later = sky->GetSchedule().LaterHours();
        const u64 bakesBefore = sky->GetBakeCount();
        Ref<EnvironmentMap> shown = present(later + 0.01, 10.0 * (later + 0.01 - 100.0));
        ASSERT_TRUE(shown && shown->HasIBL());
        EXPECT_GT(sky->GetSchedule().LaterHours(), later + 0.01);
        // The frame may start preparing the next one (its first stage counts
        // as no bake); no whole bake ran.
        EXPECT_EQ(sky->GetBakeCount(), bakesBefore);
    }

    // ---------- The computed sky (issue #2190) ----------

    namespace
    {
        // The direction a cube map's texel stands for (the GL and Vulkan face layout:
        // row 0 is t = 0).
        [[nodiscard]] glm::vec3 TexelDirection(u32 face, u32 x, u32 y, u32 size)
        {
            const f32 s = 2.0f * (static_cast<f32>(x) + 0.5f) / static_cast<f32>(size) - 1.0f;
            const f32 t = 2.0f * (static_cast<f32>(y) + 0.5f) / static_cast<f32>(size) - 1.0f;
            switch (face)
            {
                case 0:
                    return glm::normalize(glm::vec3(1.0f, -t, -s));
                case 1:
                    return glm::normalize(glm::vec3(-1.0f, -t, s));
                case 2:
                    return glm::normalize(glm::vec3(s, 1.0f, t));
                case 3:
                    return glm::normalize(glm::vec3(s, -1.0f, -t));
                case 4:
                    return glm::normalize(glm::vec3(s, -t, 1.0f));
                default:
                    return glm::normalize(glm::vec3(-s, -t, -1.0f));
            }
        }

        [[nodiscard]] std::vector<glm::vec4> ReadFace(const Ref<TextureCubemap>& cubemap, u32 face)
        {
            TArray64<u8> bytes;
            std::vector<glm::vec4> texels;
            if (!cubemap->GetFaceData(face, bytes, 0))
                return texels;
            texels.resize(static_cast<sizet>(bytes.Num()) / sizeof(glm::vec4));
            std::memcpy(texels.data(), bytes.GetData(), texels.size() * sizeof(glm::vec4));
            return texels;
        }

        [[nodiscard]] f32 Luma(const glm::vec3& c)
        {
            return glm::dot(c, glm::vec3(0.2126f, 0.7152f, 0.0722f));
        }

        [[nodiscard]] AtmosphereSkyParameters SunAt(f32 degrees)
        {
            const f32 elevation = glm::radians(degrees);
            AtmosphereSkyParameters params;
            params.SunDirection = glm::normalize(glm::vec3(0.8f * std::cos(elevation), std::sin(elevation), -0.6f * std::cos(elevation)));
            params.Air = { .Haze = 25.0f, .HeightKm = 1.5f, .GroundBrightness = 0.6f };
            params.SunStrength = 4.5f;
            return params;
        }

        // Renders in the frames RunInFrame opens, with its own physical frame number.
        struct SkyRun
        {
            Ref<TimeOfDaySky> Sky = Ref<TimeOfDaySky>::Create();
            TimeOfDaySky::Frame Frame;
        };
    } // namespace

    TEST_F(ProceduralSkyBakeTest, AHazierSkyShedsMoreLight)
    {
        // Haze takes light from the sun's beam and hands part of it to the sky, so the
        // sky's own light on level ground rises with it. Only the sky counts: the cube
        // map's lower half is the land, which gets less light in all under thick haze.
        const auto skyLight = [this](f32 turbidity)
        {
            AtmosphereSkyParameters params;
            params.SunDirection = glm::normalize(glm::vec3(0.2f, 0.8f, 0.3f));
            params.Air.Haze = ClearAir::HazeFromTurbidity(turbidity);
            params.ShowSunDisk = false;
            constexpr u32 kFace = 64;
            const auto baked = Generate(params, kFace);
            f64 light = 0.0;
            for (u32 face = 0; baked && face < 6; ++face)
            {
                const std::vector<glm::vec4> texels = ReadFace(baked->GetEnvironmentMap(), face);
                for (u32 i = 0; i < texels.size(); ++i)
                {
                    const glm::vec3 direction = TexelDirection(face, i % kFace, i / kFace, kFace);
                    const f32 longest = std::max({ std::abs(direction.x), std::abs(direction.y), std::abs(direction.z) });
                    const f32 solidAngle = 4.0f / static_cast<f32>(kFace * kFace) * longest * longest * longest;
                    light += static_cast<f64>((texels[i].r + texels[i].g + texels[i].b) * std::max(direction.y, 0.0f) * solidAngle);
                }
            }
            return light;
        };
        const f64 clear = skyLight(2.0f);
        const f64 hazy = skyLight(8.0f);
        std::cout << "[ComputedSky] the sky's light on level ground: turbidity 2 " << clear << ", turbidity 8 " << hazy << "\n";
        EXPECT_GT(clear, 0.0);
        EXPECT_GT(hazy, 1.2 * clear);
    }

    TEST_F(ProceduralSkyBakeTest, TheShaderPaintsWhatTheProcessorComputes)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        struct Case
        {
            const char* Name;
            AtmosphereSkyParameters Params;
        };
        std::vector<Case> cases{ { "noon", SunAt(40.0f) }, { "evening", SunAt(2.5f) }, { "sun just set", SunAt(-1.8f) } };
        cases.push_back({ "half overcast", SunAt(30.0f) });
        cases.back().Params.CloudCover = 0.5f;
        cases.back().Params.CloudWetness = 0.4f;
        cases.push_back({ "twilight", SunAt(-3.0f) });
        cases.back().Params.NightBlendFactor = 0.4f;
        cases.back().Params.MoonDirection = glm::normalize(glm::vec3(-0.6f, 0.4f, 0.2f));

        constexpr u32 kFace = 48;
        for (Case& c : cases)
        {
            c.Params.StarIntensity = 0.0f; // a star is smaller than a texel: position, not light
            Ref<EnvironmentMap> baked = Generate(c.Params, kFace);
            ASSERT_TRUE(baked && baked->GetEnvironmentMap()) << c.Name;
            const AtmosphereSkyUBO ubo = AtmosphereSky::ComputeUBO(c.Params, kFace);
            const f32 floor = 0.05f * std::max(Luma(glm::vec3(ubo.MeanLight)), 0.02f);

            f32 worst = 0.0f;
            glm::vec3 worstDirection(0.0f);
            u32 compared = 0;
            for (u32 face = 0; face < 6; ++face)
            {
                const std::vector<glm::vec4> texels = ReadFace(baked->GetEnvironmentMap(), face);
                ASSERT_EQ(texels.size(), static_cast<sizet>(kFace) * kFace) << c.Name << ", face " << face;
                for (u32 y = 0; y < kFace; ++y)
                    for (u32 x = 0; x < kFace; ++x)
                    {
                        const glm::vec3 direction = TexelDirection(face, x, y, kFace);
                        // At the horizon sky meets ground, and at a disc's rim light meets sky: a
                        // rounding of the direction decides the side.
                        if (std::abs(std::asin(direction.y) - ubo.SunDisk.w) < 0.002f ||
                            std::abs(glm::dot(direction, glm::vec3(ubo.SunDirection)) - ubo.SunDirection.w) < 0.0002f ||
                            std::abs(glm::dot(direction, glm::vec3(ubo.MoonDirection)) - ubo.MoonDirection.w) < 0.0002f)
                            continue;
                        const glm::vec3 expected = AtmosphereSky::EvaluateAtDirection(ubo, direction);
                        const glm::vec3 apart = glm::abs(glm::vec3(texels[static_cast<sizet>(y) * kFace + x]) - expected);
                        const f32 off = std::max({ apart.r, apart.g, apart.b }) / std::max(Luma(expected), floor);
                        ++compared;
                        if (off > worst)
                        {
                            worst = off;
                            worstDirection = direction;
                        }
                    }
            }
            std::cout << "[ComputedSky] " << TestRenderBackend::EvidenceName("") << c.Name << ": worst of " << compared << " texels " << worst << "\n";
            EXPECT_GT(compared, 6u * kFace * kFace * 9u / 10u) << c.Name;
            EXPECT_LT(worst, 0.01f) << c.Name << ", direction " << worstDirection.x << ' ' << worstDirection.y << ' ' << worstDirection.z;
        }
    }

    TEST_F(ProceduralSkyBakeTest, APicturePaintedFaceByFaceIsTheOnePaintedWhole)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        constexpr u32 kFace = 32;
        const AtmosphereSkyParameters params = SunAt(20.0f);
        Ref<EnvironmentMap> whole = Generate(params, kFace);
        ASSERT_TRUE(whole && whole->GetEnvironmentMap());

        CubemapSpecification spec;
        spec.Width = kFace;
        spec.Height = kFace;
        spec.Format = ImageFormat::RGBA32F;
        spec.GenerateMips = true;
        Ref<TextureCubemap> picture;
        SkyBake::RenderTargets targets;
        const AtmosphereSkyUBO sky = AtmosphereSky::ComputeUBO(params, kFace);
        // Three frames: two faces, one, three.
        for (const auto& [first, count] : { std::pair{ 0u, 2u }, std::pair{ 2u, 1u }, std::pair{ 3u, 3u } })
        {
            bool painted = false;
            RunInFrame([&]()
                       {
                if (!picture)
                    picture = TextureCubemap::Create(spec);
                Ref<UniformBuffer> camera = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA, "CameraMatrices", "Camera");
                Ref<UniformBuffer> block = UniformBuffer::Create(sizeof(AtmosphereSkyUBO), ShaderBindingLayout::UBO_ATMOSPHERE_SKY);
                block->SetData(&sky, sizeof(AtmosphereSkyUBO));
                painted = SkyBake::RenderSkyFaces(picture, Renderer3D::GetShaderLibrary().Get("AtmosphereSky"), camera, block, targets, first, count,
                                                  first + count == 6u); });
            ASSERT_TRUE(painted) << "faces " << first << " to " << first + count;
        }
        for (u32 mip = 0; mip < 3; ++mip)
            for (u32 face = 0; face < 6; ++face)
            {
                const glm::vec3 a = FaceMean(whole->GetEnvironmentMap(), face, mip);
                const glm::vec3 b = FaceMean(picture, face, mip);
                EXPECT_NEAR(Luma(a), Luma(b), 1.0e-4f * Luma(a)) << "face " << face << ", level " << mip;
            }
    }

    // The rule the issue asks for: no repaint in frames without a change.
    TEST_F(ProceduralSkyBakeTest, ASkyThatStandsStillDrawsNothingAndASlowOneDrawsAFraction)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        SkyRun run;
        run.Frame.MinSpanHours = 10.0 / 60.0;
        run.Frame.InputsHash = 5;
        run.Frame.Resolution = 64;
        // Fifteen degrees an hour, from 25 degrees down.
        const auto parametersAt = [](f64 hours)
        { return SunAt(25.0f - 15.0f * static_cast<f32>(hours - 40.0)); };
        const auto present = [&](f64 hours, f64 seconds)
        {
            ++run.Frame.PhysicalFrame;
            run.Frame.ClockHours = hours;
            run.Frame.RealSeconds = seconds;
            Ref<EnvironmentMap> shown;
            RunInFrame([&]()
                       { shown = run.Sky->Present(run.Frame, parametersAt); });
            return shown;
        };

        Ref<EnvironmentMap> first = present(40.0, 0.0);
        ASSERT_TRUE(first && first->HasIBL());
        for (u32 i = 1; i <= 60; ++i)
            EXPECT_EQ(present(40.0, i / 60.0).Raw(), first.Raw());
        EXPECT_EQ(run.Sky->GetBakeCount(), 1u);
        EXPECT_EQ(run.Sky->GetPaintedFaceCount(), 0u);
        EXPECT_EQ(run.Sky->GetBlendCount(), 0u);

        // KESTREL's speed 1, a minute an second, for four seconds.
        constexpr u32 kFrames = 240;
        u32 busy = 0;
        for (u32 i = 1; i <= kFrames; ++i)
        {
            const u64 before = run.Sky->GetPaintedFaceCount();
            ASSERT_TRUE(present(40.0 + i / 3600.0, 1.0 + i / 60.0));
            busy += run.Sky->GetPaintedFaceCount() != before ? 1u : 0u;
        }
        std::cout << "[ComputedSky] speed 1: " << run.Sky->GetPaintedFaceCount() << " faces in " << busy << " of " << kFrames << " frames, "
                  << run.Sky->GetPictureCount() << " pictures, " << run.Sky->GetBlendCount() << " blends\n";
        EXPECT_GT(run.Sky->GetPictureCount(), 0u);
        EXPECT_LT(run.Sky->GetPaintedFaceCount(), 6u * kFrames / 4u) << "painting all of it in every frame would be " << 6u * kFrames;
        EXPECT_LT(run.Sky->GetBlendCount(), kFrames / 4u);

        // Stopped again: the picture under way is finished at most, then nothing.
        const f64 stopped = 40.0 + kFrames / 3600.0;
        for (u32 i = 1; i <= 12; ++i)
            ASSERT_TRUE(present(stopped, 5.0 + i / 60.0));
        const u64 faces = run.Sky->GetPaintedFaceCount();
        const u64 blends = run.Sky->GetBlendCount();
        for (u32 i = 13; i <= 60; ++i)
            ASSERT_TRUE(present(stopped, 5.0 + i / 60.0));
        EXPECT_EQ(run.Sky->GetPaintedFaceCount(), faces);
        EXPECT_EQ(run.Sky->GetBlendCount(), blends);
    }

    // Weather and height have no clock to foretell them. The picture and the ambient
    // light still reach the new weather, without a jump: with the clock standing, and
    // at speed 1, where the next keyframe of the clock is ready ten seconds ahead and
    // must not hold the weather up.
    TEST_F(ProceduralSkyBakeTest, AWeatherChangeIsFollowedWithoutAJumpWhetherTheClockStandsOrRuns)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        for (const f64 rate : { 0.0, 60.0 })
        {
            SCOPED_TRACE(rate > 0.0 ? "clock at 60 times real time" : "clock standing");
            SkyRun run;
            run.Frame.MinSpanHours = 10.0 / 60.0;
            run.Frame.InputsHash = 6;
            run.Frame.Resolution = 32;
            f32 cover = 0.0f;
            // The sun stays where it is, so that only the weather changes the light.
            const auto parametersAt = [&cover](f64)
            {
                AtmosphereSkyParameters params = SunAt(35.0f);
                params.CloudCover = cover;
                params.Air.Haze = 25.0f + 20.0f * cover;
                return params;
            };
            std::vector<f32> ambient;
            std::vector<f32> picture;
            const auto present = [&](f64 seconds)
            {
                ++run.Frame.PhysicalFrame;
                run.Frame.RealSeconds = seconds;
                run.Frame.ClockHours = 12.0 + seconds * rate / 3600.0;
                Ref<EnvironmentMap> shown;
                RunInFrame([&]()
                           { shown = run.Sky->Present(run.Frame, parametersAt); });
                if (shown && shown->HasIBL())
                {
                    ambient.push_back(Luma(FaceMean(shown->GetIrradianceMap(), 2, 0)));
                    picture.push_back(Luma(FaceMean(shown->GetEnvironmentMap(), 2, 0)));
                }
                return shown;
            };
            // Half a second of standing weather first: a running clock has its next
            // keyframe ready by then.
            constexpr u32 kBefore = 30;
            for (u32 i = 0; i <= kBefore; ++i)
                ASSERT_TRUE(present(i / 60.0));

            // Two and a half seconds to a cover of 0.7, eased as WeatherSystem eases it.
            constexpr u32 kFrames = 150;
            for (u32 i = 1; i <= kFrames; ++i)
            {
                const f32 t = static_cast<f32>(i) / kFrames;
                cover = 0.7f * t * t * (3.0f - 2.0f * t);
                ASSERT_TRUE(present((kBefore + i) / 60.0));
            }
            for (u32 i = 1; i <= 60; ++i)
                ASSERT_TRUE(present((kBefore + kFrames + i) / 60.0));
            ASSERT_EQ(ambient.size(), kBefore + kFrames + 61u);

            const auto mostStep = [](const std::vector<f32>& series)
            {
                f32 most = 0.0f;
                for (sizet i = 1; i < series.size(); ++i)
                    most = std::max(most, std::abs(series[i] - series[i - 1]));
                return most;
            };
            const f32 ambientWay = std::abs(ambient.back() - ambient.front());
            const f32 pictureWay = std::abs(picture.back() - picture.front());
            std::cout << "[ComputedSky] weather, clock at " << rate << "x: ambient " << ambient.front() << " -> " << ambient.back() << ", most in a frame "
                      << mostStep(ambient) << "; picture " << picture.front() << " -> " << picture.back() << ", most " << mostStep(picture) << "; bakes "
                      << run.Sky->GetBakeCount() << ", " << run.Sky->GetPreparedCount() << " of them prepared\n";
            ASSERT_GT(ambientWay, 0.1f * ambient.front()) << "the weather changed nothing, so this proves nothing";
            // An even walk would take 1/150 of the way a frame; ease and fades make it uneven.
            EXPECT_LT(mostStep(ambient), 0.12f * ambientWay);
            EXPECT_LT(mostStep(picture), 0.05f * pictureWay);

            // Arrived: what a bake for this weather gives.
            Ref<EnvironmentMap> direct;
            RunInFrame([&]()
                       { direct = AtmosphereSky::Generate(parametersAt(12.0), 32); });
            ASSERT_TRUE(direct && direct->HasIBL());
            const f32 expected = Luma(FaceMean(direct->GetIrradianceMap(), 2, 0));
            EXPECT_NEAR(ambient.back(), expected, 0.03f * expected);
            EXPECT_NEAR(picture.back(), Luma(FaceMean(direct->GetEnvironmentMap(), 2, 0)), 0.02f * picture.back());
            // Baked whole: the first, and the one a clock needs in the frame it starts.
            EXPECT_EQ(run.Sky->GetBakeCount() - run.Sky->GetPreparedCount(), rate > 0.0 ? 2u : 1u) << "every other bake was spread over its frames";

            if (rate <= 0.0)
            {
                const u64 bakes = run.Sky->GetBakeCount();
                for (u32 i = 61; i <= 90; ++i)
                    ASSERT_TRUE(present((kBefore + kFrames + i) / 60.0));
                EXPECT_EQ(run.Sky->GetBakeCount(), bakes) << "a weather that stands bakes nothing";
            }

            // Another weather altogether, in one frame: shown at once.
            cover = 0.0f;
            ASSERT_TRUE(present((kBefore + kFrames + 91) / 60.0));
            EXPECT_NEAR(ambient.back(), ambient.front(), 0.02f * ambient.front());
        }
    }

    // The picture follows the weather at once, the ambient light fades after it. The
    // fade is measured from the light that is shown, not from the picture: a rain that
    // began in one frame had darkened the picture by a tenth before the keyframe was
    // ready, nothing seemed left to fade, and the ambient light jumped at the end.
    TEST_F(ProceduralSkyBakeTest, AWeatherChangeInOneFrameStillFadesTheAmbientLight)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        SkyRun run;
        run.Frame.MinSpanHours = 10.0 / 60.0;
        run.Frame.InputsHash = 7;
        run.Frame.Resolution = 32;
        run.Frame.ClockHours = 12.0;
        f32 wetness = 0.0f;
        const auto parametersAt = [&wetness](f64)
        {
            AtmosphereSkyParameters params = SunAt(35.0f);
            params.CloudCover = 1.0f;
            params.CloudWetness = wetness;
            return params;
        };
        std::vector<f32> ambient;
        const auto present = [&](u32 frames)
        {
            for (u32 i = 0; i < frames; ++i)
            {
                ++run.Frame.PhysicalFrame;
                run.Frame.RealSeconds = static_cast<f64>(run.Frame.PhysicalFrame) / 60.0;
                Ref<EnvironmentMap> shown;
                RunInFrame([&]()
                           { shown = run.Sky->Present(run.Frame, parametersAt); });
                ASSERT_TRUE(shown && shown->HasIBL());
                ambient.push_back(Luma(FaceMean(shown->GetIrradianceMap(), 2, 0)));
            }
        };
        ASSERT_NO_FATAL_FAILURE(present(5));
        ASSERT_EQ(run.Sky->GetBlendCount(), 0u);
        wetness = 0.2f;
        ASSERT_NO_FATAL_FAILURE(present(40));

        const f32 way = std::abs(ambient.back() - ambient.front());
        ASSERT_GT(way, 0.05f * ambient.front()) << "the rain changed nothing, so this proves nothing";
        ASSERT_EQ(run.Sky->GetBakeCount(), 2u) << "shown at once instead of faded";
        f32 most = 0.0f;
        for (sizet i = 1; i < ambient.size(); ++i)
            most = std::max(most, std::abs(ambient[i] - ambient[i - 1]));
        std::cout << "[ComputedSky] rain in one frame: ambient " << ambient.front() << " -> " << ambient.back() << ", most in a frame " << most << ", "
                  << run.Sky->GetBlendCount() << " blends\n";
        EXPECT_LT(most, 0.4f * way);
        EXPECT_GE(run.Sky->GetBlendCount(), 4u);
    }

    // At night the even light stands still while the moon and its halo cross the
    // prefiltered map. KESTREL's fastest clock puts an hour and a half between two
    // keyframes: the blend has to go on through it, or reflections jump at each.
    TEST_F(ProceduralSkyBakeTest, AtNightTheReflectionsFadeBetweenKeyframesToo)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        SkyRun run;
        run.Frame.MinSpanHours = 10.0 / 60.0;
        run.Frame.InputsHash = 8;
        run.Frame.Resolution = 32;
        const auto parametersAt = [](f64 hours)
        {
            AtmosphereSkyParameters params = SunAt(-50.0f);
            const f32 elevation = glm::radians(15.0f * static_cast<f32>(hours - 100.0));
            params.NightBlendFactor = 1.0f;
            params.StarIntensity = 0.0f;
            params.MoonIlluminatedFraction = 1.0f;
            params.MoonDirection = glm::vec3(std::cos(elevation), std::sin(elevation), 0.0f);
            return params;
        };
        constexpr u32 kFrames = 60;
        std::vector<f32> glossy;
        for (u32 i = 0; i <= kFrames; ++i)
        {
            ++run.Frame.PhysicalFrame;
            run.Frame.RealSeconds = i / 60.0;
            run.Frame.ClockHours = 100.0 + 6.0 * run.Frame.RealSeconds;
            Ref<EnvironmentMap> shown;
            RunInFrame([&]()
                       { shown = run.Sky->Present(run.Frame, parametersAt); });
            ASSERT_TRUE(shown && shown->HasIBL());
            glossy.push_back(Luma(FaceMean(shown->GetPrefilterMap(), 2, 1)));
        }
        f32 most = 0.0f;
        for (sizet i = 1; i < glossy.size(); ++i)
            most = std::max(most, std::abs(glossy[i] - glossy[i - 1]));
        const f32 way = std::abs(glossy.back() - glossy.front());
        std::cout << "[ComputedSky] six hours of night in a second: glossy light overhead " << glossy.front() << " -> " << glossy.back() << ", most in a frame "
                  << most << ", " << run.Sky->GetBlendCount() << " blends, " << run.Sky->GetBakeCount() << " bakes\n";
        ASSERT_GT(way, 0.2f * glossy.front()) << "the moon rose and nothing changed, so this proves nothing";
        EXPECT_GT(run.Sky->GetBlendCount(), kFrames * 3u / 4u);
        EXPECT_LT(most, 0.1f * way);
    }
} // namespace OloEngine::Tests
