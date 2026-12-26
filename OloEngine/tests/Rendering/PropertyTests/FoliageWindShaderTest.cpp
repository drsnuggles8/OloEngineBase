// OLO_TEST_LAYER: L2
#include "OloEnginePCH.h"
#include "RenderPropertyTest.h"
#include "TestTempDir.h"
#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/Debug/GLStateGuard.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/ShaderRegistry.h"
#include "OloEngine/Terrain/Foliage/FoliageWind.h"
#include "OloEngine/Wind/WindSystem.h"
#include <fstream>
#include <glad/gl.h>
#include <gtest/gtest.h>

namespace OloEngine::Tests
{
    TEST(FoliageWindShader, ProductionDeformationAnchorsDesynchronisesAndReprojects)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        GLStateGuard guard("FoliageWindShader", GLStateGuard::Policy::Restore);
        FramebufferSpecification spec;
        spec.Width = 16;
        spec.Height = 1;
        spec.Attachments = { FramebufferTextureFormat::RGBA16F };
        auto framebuffer = Framebuffer::Create(spec);
        auto shader = Shader::Create("assets/shaders/tests/ShaderUnit_FoliageWind.glsl");
        ASSERT_TRUE(shader);
        ASSERT_TRUE(shader->IsReady());
        framebuffer->Bind();
        glViewport(0, 0, 16, 1);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_CULL_FACE);
        shader->Bind();
        FullscreenPass pass;
        pass.Draw(0);
        glFinish();
        framebuffer->Unbind();
        std::vector<f32> pixels;
        ReadbackRgbaFloat(framebuffer->GetColorAttachmentHandle(0), 16, 1, pixels);
        ASSERT_EQ(pixels.size(), 64u);
        const auto magnitude = [&pixels](sizet column)
        { return glm::length(glm::vec3(pixels[column * 4], pixels[column * 4 + 1], pixels[column * 4 + 2])); };
        EXPECT_LT(magnitude(10), 1e-5f) << "previous wind sampled the current placement";
        EXPECT_LT(magnitude(0), 1e-5f) << "the still-air sway or its modulation changed";
        EXPECT_LT(magnitude(1), 1e-5f) << "root moved";
        EXPECT_GT(magnitude(2), 1e-4f) << "previous wind was not evaluated";
        EXPECT_LT(magnitude(3), 1e-5f) << "pause emitted wind velocity";
        EXPECT_LT(magnitude(4), 1e-5f) << "wind parameter reset emitted stale velocity";
        EXPECT_GT(magnitude(5), 1e-4f) << "canonical phases moved in lockstep";
        EXPECT_LT(magnitude(7), 0.01f) << "a flat layer under the field left the one wind model";
        EXPECT_GT(magnitude(8), 1e-3f) << "noncentral impostor history must rotate with its centre";
        EXPECT_LE(magnitude(6), FoliageWindMaximumDisplacement(2.0f, { 0.4f, 1.0f, 1.0f, 0.0f }) + 0.005f);
        // Column 9 (issue #1238): a layer with no hierarchical weights under an
        // enabled wind field, bent by an interaction, reaches foliageWindNormal.
        // If its finite difference evaluated the wind at another instant, the
        // gap would be divided by epsilon = 0.001 and the transported normal
        // would point anywhere; a small bend near the root must leave it within
        // a few degrees of +Y.
        EXPECT_GT(pixels[9 * 4], 0.9f) << "the normal Jacobian differenced two different instants";
        // Where the wind stops (#2094). Alpha carries the sway at full reach.
        ASSERT_GT(pixels[11 * 4 + 3], 0.1f);
        EXPECT_LT(magnitude(11), 1e-5f) << "a plant past the wind's reach moved, or its normal did";
        ASSERT_GT(pixels[12 * 4 + 3], 0.1f);
        EXPECT_LT(magnitude(12), 2e-3f) << "the wind does not fade out before it stops";
        for (const sizet column : { 13u, 14u, 15u })
            ASSERT_GT(pixels[column * 4 + 3], 0.1f) << column;
        EXPECT_LT(magnitude(13), 1e-5f) << "the velocity lost the sway of a plant the camera left";
        EXPECT_LT(magnitude(14), 1e-5f) << "a zoom gave a still plant a past sway";
        EXPECT_LT(magnitude(15), 1e-5f) << "the fade made a velocity without a wind history";
    }

    namespace
    {
        // Leaves the process-wide WindSystem as the test found it.
        struct RestoreWind
        {
            bool Initialized = WindSystem::IsInitialized();
            ~RestoreWind()
            {
                WindSystem::Shutdown();
                if (Initialized)
                    WindSystem::Init();
            }
        };

        constexpr u32 kWindTestPoints = 8;

        // Mirrors ShaderUnit_WindField.glsl.
        glm::vec3 WindTestPoint(u32 column)
        {
            const auto x = static_cast<f32>(column);
            return { x * 5.3f - 20.0f, x * 1.9f - 7.0f, 15.0f - x * 4.1f };
        }

        // Row 0: the gust, row 1: the turbulence, one RGBA per test point.
        void ReadWind(std::vector<f32>& pixels)
        {
            FramebufferSpecification spec;
            spec.Width = kWindTestPoints;
            spec.Height = 2;
            spec.Attachments = { FramebufferTextureFormat::RGBA32F };
            auto framebuffer = Framebuffer::Create(spec);
            auto shader = Shader::Create("assets/shaders/tests/ShaderUnit_WindField.glsl");
            ASSERT_TRUE(shader);
            ASSERT_TRUE(shader->IsReady());
            framebuffer->Bind();
            glViewport(0, 0, static_cast<GLsizei>(kWindTestPoints), 2);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_BLEND);
            glDisable(GL_CULL_FACE);
            shader->Bind();
            FullscreenPass pass;
            pass.Draw(0);
            glFinish();
            framebuffer->Unbind();
            ReadbackRgbaFloat(framebuffer->GetColorAttachmentHandle(0), kWindTestPoints, 2, pixels);
            ASSERT_EQ(pixels.size(), static_cast<sizet>(kWindTestPoints) * 2u * 4u);
        }

        glm::vec3 WindPixel(const std::vector<f32>& pixels, u32 row, u32 column)
        {
            const sizet base = (static_cast<sizet>(row) * kWindTestPoints + column) * 4u;
            return { pixels[base], pixels[base + 1], pixels[base + 2] };
        }
    } // namespace

    // Trees, particles and lifts answer one gust (#2094): the GLSL formula and
    // the CPU's agree at every point, and the volume adds only turbulence.
    TEST(FoliageWindShader, TheGpuAndCpuReadOneGustAndTheVolumeIsMadeForItsReadersOnly)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const RestoreWind restore;
        WindSystem::Shutdown();
        GLStateGuard guard("WindField", GLStateGuard::Policy::Restore);
        WindSystem::Init();
        ASSERT_TRUE(WindSystem::IsInitialized());

        WindSettings settings;
        settings.Enabled = true;
        settings.Direction = glm::normalize(glm::vec3(1.0f, 0.0f, -0.4f));
        settings.Speed = 9.0f;
        settings.GustStrength = 1.7f;
        settings.GustFrequency = 0.13f;
        settings.TurbulenceIntensity = 0.5f;
        settings.TurbulenceScale = 0.02f;
        settings.GridWorldSize = 64.0f;

        // Frames nobody blows a particle through dispatch nothing.
        for (u32 frame = 0; frame < 3; ++frame)
            WindSystem::Update(settings, glm::vec3(0.0f), 20.0f + static_cast<f32>(frame), 19.0f + static_cast<f32>(frame));
        EXPECT_EQ(WindSystem::GetTurbulenceGenerations(), 0u);

        std::vector<f32> coarse;
        std::vector<f32> fine;
        for (const u32 resolution : { 64u, 128u })
        {
            settings.GridResolution = resolution;
            WindSystem::Update(settings, glm::vec3(0.0f), 23.0f, 22.9f);
            const u64 before = WindSystem::GetTurbulenceGenerations();
            WindSystem::PrepareTurbulence();
            WindSystem::PrepareTurbulence();
            EXPECT_EQ(WindSystem::GetTurbulenceGenerations(), before + 1u) << "one volume a frame, however many readers";
            ReadWind(resolution == 64u ? coarse : fine);
            if (HasFatalFailure())
                return;
        }

        const auto field = WindField::From(settings, 23.0f);
        f32 spread = 0.0f;
        for (u32 column = 0; column < kWindTestPoints; ++column)
        {
            const auto expected = field.VelocityAt(WindTestPoint(column));
            EXPECT_LT(glm::distance(WindPixel(fine, 0, column), expected), 0.01f) << "point " << column;
            // The same place in a coarser grid is the same turbulence. The
            // sampler used to stretch a 64-voxel grid over all 128.
            EXPECT_LT(glm::distance(WindPixel(coarse, 1, column), WindPixel(fine, 1, column)), 0.25f) << "point " << column;
            spread = std::max(spread, glm::distance(WindPixel(fine, 1, column), WindPixel(fine, 1, 0)));
        }
        EXPECT_GT(spread, 1.0f) << "the turbulence does not vary, so the comparison above shows nothing";

        settings.TurbulenceIntensity = 0.0f;
        WindSystem::Update(settings, glm::vec3(0.0f), 24.0f, 23.0f);
        const u64 before = WindSystem::GetTurbulenceGenerations();
        WindSystem::PrepareTurbulence();
        EXPECT_EQ(WindSystem::GetTurbulenceGenerations(), before) << "a wind without turbulence needs no volume";
    }

    TEST(FoliageWindShader, ReinitializationRequiresAFrameBeforeWindHistoryIsValid)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const RestoreWind restore;
        WindSystem::Shutdown();
        GLStateGuard guard("WindLifecycle", GLStateGuard::Policy::Restore);
        for (const bool enabled : { false, true })
            for (u32 lifecycle = 0; lifecycle < 2; ++lifecycle)
            {
                SCOPED_TRACE(::testing::Message() << "enabled=" << enabled << " lifecycle=" << lifecycle);
                WindSystem::Init();
                ASSERT_TRUE(WindSystem::IsInitialized());
                EXPECT_FALSE(WindSystem::HasStableParameters());
                EXPECT_FLOAT_EQ(WindSystem::GetGPUData().TimeAndFlags.x, 0.0f);
                EXPECT_FLOAT_EQ(WindSystem::GetGPUData().TimeAndFlags.w, 0.0f);
                WindSettings settings;
                settings.Enabled = enabled;
                settings.GridResolution = 1;
                WindSystem::Update(settings, glm::vec3(0.0f), 0.25f, 0.0f);
                EXPECT_FALSE(WindSystem::HasStableParameters());
                EXPECT_FLOAT_EQ(WindSystem::GetGPUData().TimeAndFlags.w, 0.0f);
                WindSystem::Update(settings, glm::vec3(0.0f), 0.75f, 0.25f);
                EXPECT_TRUE(WindSystem::HasStableParameters());
                EXPECT_FLOAT_EQ(WindSystem::GetGPUData().TimeAndFlags.x, 0.75f);
                EXPECT_FLOAT_EQ(WindSystem::GetGPUData().TimeAndFlags.w, 0.25f);
                // Another strength reaches the GPU whether the wind blows or not.
                settings.GustStrength += 0.1f;
                WindSystem::Update(settings, glm::vec3(0.0f), 0.75f, 0.75f);
                EXPECT_FALSE(WindSystem::HasStableParameters());
                WindSystem::Update(settings, glm::vec3(0.0f), 0.75f, 0.75f);
                EXPECT_TRUE(WindSystem::HasStableParameters());
                WindSystem::Shutdown();
            }

        // Boot against a broken private copy, then reload the production
        // shader from the fixture's normal working directory.
        {
            struct RestoreDirectory
            {
                std::filesystem::path Original = std::filesystem::current_path();
                ~RestoreDirectory()
                {
                    std::error_code ec;
                    std::filesystem::current_path(Original, ec);
                    EXPECT_FALSE(ec) << ec.message();
                }
            } restoreDirectory;
            const auto shader = TempFile("assets/shaders/compute/Wind_Generate.comp");
            std::filesystem::create_directories(shader.parent_path());
            std::ofstream broken(shader);
            broken << "#version 460 core\n#error broken wind\n";
            broken.close();
            ASSERT_TRUE(broken.good());
            std::filesystem::current_path(TempDir());
            WindSystem::Init();
        }
        ASSERT_TRUE(WindSystem::IsInitialized());
        WindSettings settings;
        settings.Enabled = true;
        settings.GridResolution = 1;
        WindSystem::Update(settings, glm::vec3(0.0f), 0.25f, 0.0f);
        // The trees still sway: only the particles' turbulence needs the volume.
        EXPECT_FLOAT_EQ(WindSystem::GetGPUData().TimeAndFlags.y, 1.0f);
        EXPECT_FLOAT_EQ(WindSystem::GetGPUData().GustAndTurbulence.z, 0.0f);
        auto generators = ShaderRegistry::Get().FindComputeShaders("Wind_Generate");
        ASSERT_EQ(generators.size(), 1u);
        ASSERT_FALSE(generators.front()->IsValid());
        ASSERT_TRUE(generators.front()->Reload());
        WindSystem::Update(settings, glm::vec3(0.0f), 0.5f, 0.25f);
        EXPECT_FLOAT_EQ(WindSystem::GetGPUData().GustAndTurbulence.z, settings.TurbulenceIntensity);
        EXPECT_FALSE(WindSystem::HasStableParameters());
        WindSystem::Shutdown();
    }
} // namespace OloEngine::Tests
