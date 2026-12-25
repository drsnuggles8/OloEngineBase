// OLO_TEST_LAYER: L4
// =============================================================================
// MaterialSamplerContractTest.cpp — which sampler state a material map asks for, and
// who owns the sampler on an OpenGL texture unit (issue #2168).
//
// A GL sampler object on a unit overrides the state of EVERY texture bound there
// afterwards. The engine had none on the slot path, so this is the contract that
// keeps a material's sampler from reaching a UI quad, a lookup table or a depth map
// that uses the unit next.
// =============================================================================

#include "OloEnginePCH.h"

#include "RenderPropertyTest.h"

#define GLFW_INCLUDE_NONE
#include <glad/gl.h>

#include <gtest/gtest.h>

#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/MaterialFiltering.h"
#include "OloEngine/Renderer/RHI/RHIResources.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Texture.h"
#include "Platform/OpenGL/OpenGLSamplers.h"

#include <algorithm>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kUnit = 5;

        [[nodiscard]] GLuint SamplerOn(u32 unit)
        {
            GLint sampler = 0;
            ::glGetIntegeri_v(GL_SAMPLER_BINDING, unit, &sampler);
            return static_cast<GLuint>(sampler);
        }

        [[nodiscard]] f32 AnisotropyOf(GLuint sampler)
        {
            GLfloat value = 0.0f;
            ::glGetSamplerParameterfv(sampler, GL_TEXTURE_MAX_ANISOTROPY, &value);
            return value;
        }
    } // namespace

    TEST(MaterialSampler, TheSurfaceStateIsTheMaterialStateWithADegree)
    {
        const RHI::SamplerDesc& isotropic = HeapBinding::MaterialTexture2DSampler();
        EXPECT_FLOAT_EQ(isotropic.MaxAnisotropy, 1.0f)
            << "the ray and path tracers, the BRDF table and single-level maps read this one";
        EXPECT_EQ(HeapBinding::MaterialSurfaceSampler(1u), isotropic) << "degree 1 must share the isotropic descriptor";

        for (const u32 degree : { 2u, 4u, 8u, 16u })
        {
            RHI::SamplerDesc surface = HeapBinding::MaterialSurfaceSampler(degree);
            EXPECT_FLOAT_EQ(surface.MaxAnisotropy, static_cast<f32>(degree));
            surface.MaxAnisotropy = 1.0f;
            EXPECT_EQ(surface, isotropic) << "only the anisotropy may differ";
        }
        EXPECT_FLOAT_EQ(HeapBinding::MaterialSurfaceSampler(0u).MaxAnisotropy, 1.0f);
        EXPECT_FLOAT_EQ(HeapBinding::MaterialSurfaceSampler(1000u).MaxAnisotropy, static_cast<f32>(kMaterialAnisotropyMax));
    }

    // Vulkan and OpenGL's bindless heap sample a shadow map with this descriptor, OpenGL's
    // slot path with the raw view's own state, which is point-sampled. Linear here let the
    // soft-shadow blocker search read depths no surface has on the first two (issue #2236).
    TEST(ShadowDepthSampler, TheRawViewIsPointSampledAndTheComparisonIsFiltered)
    {
        const RHI::SamplerDesc raw = HeapBinding::ShadowDepthSampler(false);
        EXPECT_EQ(raw.Compare, RHI::CompareOp::Never);
        EXPECT_EQ(raw.MinFilter, RHI::Filter::Nearest);
        EXPECT_EQ(raw.MagFilter, RHI::Filter::Nearest);
        EXPECT_FALSE(raw.LinearMipFilter);

        const RHI::SamplerDesc comparison = HeapBinding::ShadowDepthSampler(true);
        EXPECT_EQ(comparison.Compare, RHI::CompareOp::LessOrEqual);
        EXPECT_EQ(comparison.MinFilter, RHI::Filter::Linear) << "the free 2x2 filter of every tap";
        EXPECT_EQ(comparison.MagFilter, RHI::Filter::Linear);
    }

    TEST(MaterialSampler, AUnitsSamplerGoesWithItsTexture)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        TextureSpecification spec;
        spec.Width = 16;
        spec.Height = 16;
        const Ref<Texture2D> texture = Texture2D::Create(spec);
        ASSERT_TRUE(texture && texture->IsLoaded());
        const RHI::ResourceHandle handle = texture->GetRHIHandle();
        GLfloat deviceMax = 1.0f;
        ::glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &deviceMax);

        RenderCommand::BindTexture(kUnit, handle, HeapBinding::MaterialSurfaceSampler(8u));
        const GLuint eight = SamplerOn(kUnit);
        ASSERT_NE(eight, 0u) << "the slot path dropped the material's anisotropy";
        EXPECT_FLOAT_EQ(AnisotropyOf(eight), std::min(8.0f, deviceMax));
        EXPECT_EQ(OpenGLSamplers::SamplerOnUnit(kUnit), eight);

        // Every other way a texture reaches a unit takes the sampler off it.
        RenderCommand::BindTexture(kUnit, handle);
        EXPECT_EQ(SamplerOn(kUnit), 0u) << "a plain bind left the material's sampler on the unit";

        RenderCommand::BindTexture(kUnit, handle, HeapBinding::MaterialSurfaceSampler(8u));
        EXPECT_EQ(SamplerOn(kUnit), eight) << "the same state must reuse its object";
        texture->Bind(kUnit);
        EXPECT_EQ(SamplerOn(kUnit), 0u) << "Texture2D::Bind left the material's sampler on the unit";

        RenderCommand::BindTexture(kUnit, handle, HeapBinding::MaterialSurfaceSampler(8u));
        RenderCommand::BindTexture(kUnit, handle, HeapBinding::MaterialSurfaceSampler(1u));
        EXPECT_EQ(SamplerOn(kUnit), 0u) << "degree 1 samples with the texture's own state";

        // Shadow maps state a comparison sampler explicitly; on the slot path their
        // texture object carries it, and that has not changed.
        RenderCommand::BindTexture(kUnit, handle, HeapBinding::ShadowDepthSampler(true));
        EXPECT_EQ(SamplerOn(kUnit), 0u);

        // The object cache is bounded by the states, not the binds.
        const u32 objects = OpenGLSamplers::ObjectCount();
        for (u32 i = 0; i < 20u; ++i)
            RenderCommand::BindTexture(kUnit, handle, HeapBinding::MaterialSurfaceSampler(8u));
        EXPECT_EQ(OpenGLSamplers::ObjectCount(), objects);

        RenderCommand::ReleaseTextureSamplers();
        EXPECT_EQ(SamplerOn(kUnit), 0u) << "the end of a view must leave no sampler on a unit";
        ::glBindTextureUnit(kUnit, 0);
    }
} // namespace OloEngine::Tests
