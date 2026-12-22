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
        spec.Width = 11;
        spec.Height = 1;
        spec.Attachments = { FramebufferTextureFormat::RGBA16F };
        auto framebuffer = Framebuffer::Create(spec);
        auto shader = Shader::Create("assets/shaders/tests/ShaderUnit_FoliageWind.glsl");
        ASSERT_TRUE(shader);
        ASSERT_TRUE(shader->IsReady());
        framebuffer->Bind();
        glViewport(0, 0, 11, 1);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_CULL_FACE);
        shader->Bind();
        FullscreenPass pass;
        pass.Draw(0);
        glFinish();
        framebuffer->Unbind();
        std::vector<f32> pixels;
        ReadbackRgbaFloat(framebuffer->GetColorAttachmentHandle(0), 11, 1, pixels);
        ASSERT_EQ(pixels.size(), 44u);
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
    }
    TEST(FoliageWindShader, ReinitializationRequiresAFrameBeforeWindHistoryIsValid)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const bool restoreInitialized = WindSystem::IsInitialized();
        WindSystem::Shutdown();
        struct RestoreWind
        {
            bool Initialized;
            ~RestoreWind()
            {
                WindSystem::Shutdown();
                if (Initialized)
                    WindSystem::Init();
            }
        } restore{ restoreInitialized };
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
                WindSystem::Update(settings, glm::vec3(0.0f), Timestep(0.25f));
                EXPECT_FALSE(WindSystem::HasStableParameters());
                EXPECT_FLOAT_EQ(WindSystem::GetGPUData().TimeAndFlags.w, 0.0f);
                WindSystem::Update(settings, glm::vec3(0.0f), Timestep(0.5f));
                EXPECT_TRUE(WindSystem::HasStableParameters());
                EXPECT_FLOAT_EQ(WindSystem::GetGPUData().TimeAndFlags.x, 0.75f);
                EXPECT_FLOAT_EQ(WindSystem::GetGPUData().TimeAndFlags.w, 0.25f);
                settings.Speed += 1.0f;
                WindSystem::Update(settings, glm::vec3(0.0f), Timestep(0.0f));
                EXPECT_FALSE(WindSystem::HasStableParameters());
                WindSystem::Update(settings, glm::vec3(0.0f), Timestep(0.0f));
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
        WindSystem::Update(settings, glm::vec3(0.0f), Timestep(0.25f));
        EXPECT_FLOAT_EQ(WindSystem::GetGPUData().TimeAndFlags.y, 0.0f);
        auto generators = ShaderRegistry::Get().FindComputeShaders("Wind_Generate");
        ASSERT_EQ(generators.size(), 1u);
        ASSERT_FALSE(generators.front()->IsValid());
        ASSERT_TRUE(generators.front()->Reload());
        WindSystem::Update(settings, glm::vec3(0.0f), Timestep(0.25f));
        EXPECT_FLOAT_EQ(WindSystem::GetGPUData().TimeAndFlags.y, 1.0f);
        EXPECT_FALSE(WindSystem::HasStableParameters());
        WindSystem::Shutdown();
    }
} // namespace OloEngine::Tests
