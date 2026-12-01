// OLO_TEST_LAYER: L4
// =============================================================================
// GLCubeMapSeamlessTest — GL samples cube maps seamlessly, as Vulkan always does.
//
// Without GL_TEXTURE_CUBE_MAP_SEAMLESS a linear cube read near a face edge
// clamps to that face, so prefiltered IBL and probe radiance carried a seam on
// GL that the Vulkan frame did not. OpenGLRendererAPI::Init enables it.
//
// The fixture only guarantees Renderer::Init has run on the GL context. The
// first case reads the capability back; the second samples it: a cube whose
// +X face is white and every other face black, read linearly a quarter texel
// inside +Y's edge with +X. Clamped to +Y the read is black; seamless, it
// takes in +X's white.
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"

#include "OloEngine/Renderer/Debug/GLStateGuard.h"

#include <gtest/gtest.h>

#include <glad/gl.h>

#include <array>
#include <vector>

namespace OloEngine::Tests
{
    class GLCubeMapSeamless : public RendererAttachedTest
    {
      protected:
        void BuildScene() override
        {
            // Intentionally empty: only Renderer::Init's GL state is under test.
        }
    };

    TEST_F(GLCubeMapSeamless, RendererInitEnablesSeamlessCubeSampling)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        if (TestRenderBackend::IsVulkanProcess())
            GTEST_SKIP() << "Vulkan cube sampling is always seamless; this pins the GL capability";

        EXPECT_EQ(::glIsEnabled(GL_TEXTURE_CUBE_MAP_SEAMLESS), GL_TRUE)
            << "a linear cube read near a face edge clamps to that face on GL";
    }

    TEST_F(GLCubeMapSeamless, ALinearReadAtAFaceEdgeTakesInTheAdjacentFace)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        if (TestRenderBackend::IsVulkanProcess())
            GTEST_SKIP() << "Vulkan cube sampling is always seamless; this pins the GL capability";

        GLStateGuard guard("GLCubeMapSeamlessTest", GLStateGuard::Policy::Restore);

        constexpr GLsizei kSize = 4;
        GLuint cube = 0;
        ::glCreateTextures(GL_TEXTURE_CUBE_MAP, 1, &cube);
        ::glTextureStorage2D(cube, 1, GL_RGBA8, kSize, kSize);
        ::glTextureParameteri(cube, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        ::glTextureParameteri(cube, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        ::glTextureParameteri(cube, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        ::glTextureParameteri(cube, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        for (GLint face = 0; face < 6; ++face)
        {
            const u8 v = face == 0 ? 255u : 0u; // +X white, the rest black
            const std::vector<u8> texels(static_cast<sizet>(kSize) * kSize * 4u, v);
            ::glTextureSubImage3D(cube, 0, 0, 0, face, kSize, kSize, 1, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
        }

        // One point, one fragment: read the cube along u_Dir, write red.
        const char* const vs = "#version 460\n"
                               "void main() { gl_Position = vec4(0.0, 0.0, 0.0, 1.0); gl_PointSize = 1.0; }\n";
        const char* const fs = "#version 460\n"
                               "layout(binding = 0) uniform samplerCube u_Cube;\n"
                               "layout(location = 0) uniform vec3 u_Dir;\n"
                               "layout(location = 0) out vec4 o_Color;\n"
                               "void main() { o_Color = vec4(textureLod(u_Cube, u_Dir, 0.0).rrr, 1.0); }\n";
        const auto compile = [](GLenum stage, const char* source)
        {
            const GLuint shader = ::glCreateShader(stage);
            ::glShaderSource(shader, 1, &source, nullptr);
            ::glCompileShader(shader);
            return shader;
        };
        const GLuint vsId = compile(GL_VERTEX_SHADER, vs);
        const GLuint fsId = compile(GL_FRAGMENT_SHADER, fs);
        const GLuint program = ::glCreateProgram();
        ::glAttachShader(program, vsId);
        ::glAttachShader(program, fsId);
        ::glLinkProgram(program);
        GLint linked = 0;
        ::glGetProgramiv(program, GL_LINK_STATUS, &linked);

        GLuint target = 0;
        ::glCreateTextures(GL_TEXTURE_2D, 1, &target);
        ::glTextureStorage2D(target, 1, GL_RGBA8, 1, 1);
        GLuint fbo = 0;
        ::glCreateFramebuffers(1, &fbo);
        ::glNamedFramebufferTexture(fbo, GL_COLOR_ATTACHMENT0, target, 0);
        GLuint vao = 0;
        ::glCreateVertexArrays(1, &vao);

        const auto readAt = [&](f32 x, f32 y, f32 z)
        {
            ::glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            ::glViewport(0, 0, 1, 1);
            ::glDisable(GL_DEPTH_TEST);
            ::glDisable(GL_BLEND);
            ::glUseProgram(program);
            ::glUniform3f(0, x, y, z);
            ::glBindTextureUnit(0, cube);
            ::glBindVertexArray(vao);
            ::glDrawArrays(GL_POINTS, 0, 1);
            std::array<u8, 4> px{};
            ::glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
            return px[0];
        };
        // On +Y (major axis y) sc = x, so x / y = 1 - 0.5 / kSize is a quarter
        // texel inside the edge +Y shares with +X.
        const f32 edge = 1.0f - (0.5f / static_cast<f32>(kSize));
        const u8 atEdge = linked == GL_TRUE ? readAt(edge, 1.0f, 0.0f) : 0u;
        const u8 atCentre = linked == GL_TRUE ? readAt(0.0f, 1.0f, 0.0f) : 255u;
        // Negative control: the same read with the capability off clamps to +Y.
        const GLboolean wasSeamless = ::glIsEnabled(GL_TEXTURE_CUBE_MAP_SEAMLESS);
        ::glDisable(GL_TEXTURE_CUBE_MAP_SEAMLESS);
        const u8 perFace = linked == GL_TRUE ? readAt(edge, 1.0f, 0.0f) : 255u;
        if (wasSeamless == GL_TRUE)
            ::glEnable(GL_TEXTURE_CUBE_MAP_SEAMLESS);

        // Unbind before deleting (testing-architecture rules 8 and 10).
        ::glBindVertexArray(0);
        ::glBindTextureUnit(0, 0);
        ::glUseProgram(0);
        ::glBindFramebuffer(GL_FRAMEBUFFER, 0);
        ::glDeleteVertexArrays(1, &vao);
        ::glDeleteFramebuffers(1, &fbo);
        ::glDeleteTextures(1, &target);
        ::glDeleteProgram(program);
        ::glDeleteShader(vsId);
        ::glDeleteShader(fsId);
        ::glDeleteTextures(1, &cube);

        ASSERT_EQ(linked, GL_TRUE) << "the sampling program did not link";
        EXPECT_EQ(atCentre, 0u) << "control: the middle of +Y must read +Y's black";
        EXPECT_LT(perFace, 8u) << "control: with the capability off the edge read should clamp to +Y's black";
        EXPECT_GT(atEdge, 40u) << "a read a quarter texel from +Y's edge with +X took nothing from +X: the cube is "
                                  "sampled per face, not seamlessly";
    }
} // namespace OloEngine::Tests
