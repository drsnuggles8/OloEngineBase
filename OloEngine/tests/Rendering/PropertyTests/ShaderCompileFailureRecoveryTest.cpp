// =============================================================================
// ShaderCompileFailureRecoveryTest.cpp
//
// Regression test for issue #568 — a user-authored GLSL compile/link failure
// used to be treated as an engineering invariant violation: `OpenGLShader`
// logged the error and then called `OLO_CORE_VERIFY(false, ...)`, which
// `OLO_DEBUGBREAK()`s in Debug builds and crashes the editor whenever a
// developer edits a shader into a broken state (the normal hot-reload
// iteration loop). This drives the real compile path — `Shader::Create`
// through `OpenGLShader`'s source-string constructor — with deliberately
// broken GLSL and asserts the process survives and the shader lands in
// `ShaderCompilationStatus::Failed` instead.
//
// Classification: shaderpipe (within-shader-compile-pipeline contract, not
// GLSL math correctness (L2) or GPU state (L4)).
// =============================================================================
// OLO_TEST_LAYER: shaderpipe
#include "OloEnginePCH.h"

#include "RenderPropertyTest.h"
#include "../ScopedIndexedGLState.h"

#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/Debug/GLStateGuard.h"
#include "OloEngine/Renderer/PipelineReadiness.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/ShaderDebugUtils.h"
#include "OloEngine/Renderer/ShaderLibrary.h"
#include "OloEngine/Renderer/ShaderPack.h"
#include "OloEngine/Renderer/ShaderRegistry.h"
#include "OloEngine/Renderer/ShaderResourceRegistry.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "Platform/OpenGL/OpenGLBlockContract.h"
#include "Platform/OpenGL/OpenGLShader.h"

#include "TestTempDir.h"

#include <gtest/gtest.h>
#include <glad/gl.h>

#include <array>
#include <fstream>
#include <span>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        // These tests construct throwaway shaders with pseudo file paths (the
        // source-string constructor uses the shader name as its "path"), so a
        // real on-disk shader cache entry for them would have no corresponding
        // production .glsl and permanently trip
        // AssetContentValidity.ShaderCacheEntriesAllHaveLiveGlslSources. Disable
        // the process-wide cache for the lifetime of the test and restore
        // whatever state it had on entry.
        struct ScopedDisableShaderCache
        {
            bool m_WasDisabled = ShaderDebugUtils::IsShaderCacheDisabled();
            ScopedDisableShaderCache()
            {
                ShaderDebugUtils::SetDisableShaderCache(true);
            }
            ~ScopedDisableShaderCache()
            {
                ShaderDebugUtils::SetDisableShaderCache(m_WasDisabled);
            }
        };

        constexpr const char* kValidVertexSrc = R"(
            #version 450 core
            layout(location = 0) in vec3 a_Position;
            void main()
            {
                gl_Position = vec4(a_Position, 1.0);
            }
        )";

        constexpr const char* kValidFragmentSrc = R"(
            #version 450 core
            layout(location = 0) out vec4 o_Color;
            void main()
            {
                o_Color = vec4(1.0);
            }
        )";

        // Deliberate GLSL syntax error: an undeclared type and a missing
        // semicolon. shaderc must reject this at the SPIR-V compile stage —
        // the same stage that crashed in the issue's repro.
        constexpr const char* kBrokenVertexSrc = R"(
            #version 450 core
            layout(location = 0) in vec3 a_Position;
            void main()
            {
                gl_Position = totally_not_a_type(a_Position, 1.0)
            }
        )";
        constexpr const char* kTintFragmentSrc = R"(
            #version 450 core
            layout(std140, binding = 13) uniform Tint { vec4 u_Color; };
            layout(location = 0) out vec4 o_Color;
            void main() { o_Color = u_Color; }
        )";
    } // namespace

    TEST(ShaderCompileFailureRecovery, RegistryInitializationKeepsThePreparedBindings)
    {
        ScopedDisableShaderCache noCache;
        const auto path = TempFile("PreparedBindings.glsl");
        std::ofstream(path) << "#type vertex\n"
                            << kValidVertexSrc << "#type fragment\n"
                            << kTintFragmentSrc;

        // Reflection runs during CPU preparation. The registry acquires its
        // owner later, once the shader is in a Ref.
        const FString file(path.generic_string());
        auto prepared = OpenGLShader::PrepareBatch(std::span{ &file, sizet{ 1 } }, nullptr);
        ASSERT_EQ(prepared.Num(), 1);
        ASSERT_NE(prepared[0], nullptr);
        auto* registry = prepared[0]->GetResourceRegistry();
        ASSERT_NE(registry->GetBinding("Tint"), nullptr);
        registry->Initialize();
        ASSERT_NE(registry->GetBinding("Tint"), nullptr);
        EXPECT_EQ(registry->GetBinding("Tint")->BindingPoint, 13u);
    }

    TEST(ShaderCompileFailureRecovery, MalformedStageMarkersRejectTheWholeFile)
    {
        const auto path = TempFile("MalformedStage.glsl");
        for (const char* marker : { "#type", "#type fragment\n", "#type unknown\nvoid main() {}\n" })
        {
            SCOPED_TRACE(marker);
            std::ofstream(path) << "#type vertex\n"
                                << kValidVertexSrc << marker;
            EXPECT_TRUE(OpenGLShader::ComputeContentHash(path.generic_string()).empty());
        }
    }

    TEST(ShaderCompileFailureRecovery, MissingNestedIncludeFailsOnlyWhenActive)
    {
        ScopedDisableShaderCache noCache;
        const auto path = TempFile("NestedInclude.glsl");
        const auto header = TempFile("Feature.glsl");
        const auto include = "#include \"" + header.generic_string() + "\"\n";
        const FString file(path.generic_string());
        const auto check = [&](const char* contents, bool expectCompiled, bool inactiveFirst = false, const char* use = "")
        {
            SCOPED_TRACE(contents);
            std::ofstream(path) << "#type vertex\n"
                                << kValidVertexSrc << "#type fragment\n#version 450 core\n"
                                << (inactiveFirst ? "#if 0\n" + include + "#endif\n" : "")
                                << include << include << "void main() { " << use << " }\n";
            std::ofstream(header) << contents;
            auto prepared = OpenGLShader::PrepareBatch(std::span{ &file, sizet{ 1 } }, nullptr);
            ASSERT_EQ(prepared.Num(), 1);
            ASSERT_NE(prepared[0], nullptr);
            const auto& shader = static_cast<const OpenGLShader&>(*prepared[0]);
            EXPECT_EQ(shader.GetOpenGLSPIRV().size(), expectCompiled ? 2u : 0u);
        };
        check("#include \"Options.glsl\"\n", false);
        check("#include \"Options.glsl\"\n", false, true);
        check("#if 0\n#include \"Options.glsl\"\n#endif\nfloat declaredOnce;\n", true);
        // The inactive copy must not consume a successful child. The two
        // active copies must still declare the function only once.
        std::ofstream(TempFile("Value.glsl")) << "float value() { return 1.0; }\n";
        check("#include \"Value.glsl\"\n", true, true, "float result = value();");
        check("#include \"Value.glsl\"\n#if 0\n#include \"Options.glsl\"\n#endif\nfloat useValue() { return value(); }\n", true, true);
        check("/* #include \"Options.glsl\" */\n/*\n#include \"Options.glsl\"\n*/\n", true);

        // An existing, empty header is a valid no-op.
        std::ofstream{ TempFile("Options.glsl") }.close();
        check("#include \"Options.glsl\"\n", true);
    }

    TEST(ShaderCompileFailureRecovery, MissingIncludeFanOutIsBounded)
    {
        const auto root = TempFile("H0.glsl").parent_path();
        std::ofstream(root / "H0.glsl") << "#include \"Absent.glsl\"\n";
        for (int i = 1; i <= 20; ++i)
        {
            const auto include = "#include \"H" + std::to_string(i - 1) + ".glsl\"\n";
            std::ofstream(root / ("H" + std::to_string(i) + ".glsl")) << include << include;
        }
        std::ofstream(root / "Live.glsl") << "#ifndef LIVE_GLSL\n#define LIVE_GLSL\n#include \"Value.glsl\"\n#endif\n";
        std::ofstream(root / "Value.glsl") << "float liveValue = 1.0;\n";
        // Both the parent and its child have already been visited twice
        // when the inactive fan-out exhausts the shared replay budget.
        const auto source = "#define OFF 0\n# if OFF\n#include \"Live.glsl\"\n#include \"Live.glsl\"\n"
                            "#include \"H20.glsl\"\n#else\n#include \"Live.glsl\"\n# endif\n";
        const auto expanded = OpenGLShader::ProcessIncludes(source, root.string());
        const auto limit = expanded.find("#error Shader include expansion limit exceeded");
        ASSERT_NE(limit, std::string::npos);
        EXPECT_NE(expanded.find("float liveValue = 1.0;", limit), std::string::npos);
        EXPECT_LT(expanded.size(), 512u * 1024u);
        EXPECT_NE(expanded.find("#error Failed to include: Absent.glsl"), std::string::npos);

        ScopedDisableShaderCache noCache;
        const auto path = TempFile("FanOut.glsl");
        std::ofstream(root / "Branch.glsl") << source;
        std::ofstream(path) << "#type vertex\n"
                            << kValidVertexSrc << "#type fragment\n#version 450 core\n"
                            << "#include \"" << (root / "Branch.glsl").generic_string() << "\"\n"
                            << "layout(location = 0) out vec4 color;\nvoid main() { color = vec4(liveValue); }\n";
        const FString file(path.generic_string());
        auto prepared = OpenGLShader::PrepareBatch(std::span{ &file, sizet{ 1 } }, nullptr);
        ASSERT_EQ(prepared.Num(), 1);
        ASSERT_NE(prepared[0], nullptr);
        EXPECT_EQ(static_cast<const OpenGLShader&>(*prepared[0]).GetOpenGLSPIRV().size(), 2u);
    }

    TEST(ShaderCompileFailureRecovery, RejectedEditLeavesACpuPreparedShaderPending)
    {
        // A headless pack bake has compiled artifacts but no GL program.
        // Rejecting an edit must neither promote that shader nor call GL.
        ScopedDisableShaderCache noCache;
        const auto path = TempFile("PendingReload.glsl");
        std::ofstream(path) << "#type vertex\n"
                            << kValidVertexSrc << "#type fragment\n"
                            << kTintFragmentSrc;
        const FString file(path.generic_string());
        auto prepared = OpenGLShader::PrepareBatch(std::span{ &file, sizet{ 1 } }, nullptr);
        ASSERT_EQ(prepared.Num(), 1);
        ASSERT_NE(prepared[0], nullptr);
        auto& shader = static_cast<OpenGLShader&>(*prepared[0]);
        ASSERT_EQ(shader.GetCompilationStatus(), ShaderCompilationStatus::Pending);
        const auto sources = shader.GetOriginalSourceCode();
        const auto vulkan = shader.GetVulkanSPIRV();
        const auto opengl = shader.GetOpenGLSPIRV();
        ASSERT_EQ(vulkan.size(), 2u);
        ASSERT_EQ(opengl.size(), 2u);

        std::ofstream(path) << "#type vertex\n"
                            << kBrokenVertexSrc << "#type fragment\n"
                            << kValidFragmentSrc;
        EXPECT_FALSE(shader.Reload());
        EXPECT_EQ(shader.GetCompilationStatus(), ShaderCompilationStatus::Pending);
        EXPECT_EQ(shader.GetRendererID(), 0u);
        EXPECT_EQ(shader.GetReloadRevision(), 0u);
        EXPECT_EQ(shader.GetOriginalSourceCode(), sources);
        EXPECT_EQ(shader.GetVulkanSPIRV(), vulkan);
        EXPECT_EQ(shader.GetOpenGLSPIRV(), opengl);
        EXPECT_NE(shader.GetResourceRegistry()->GetBinding("Tint"), nullptr);
        const auto named = ShaderRegistry::Get().FindShaders(shader.GetName());
        ASSERT_EQ(named.size(), 1u);
        EXPECT_EQ(named.front().get(), &shader);
    }

    TEST(ShaderCompileFailureRecovery, BrokenVertexSourceDoesNotCrashAndReachesFailedStatus)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedDisableShaderCache noCache;

        // Previously this call would OLO_DEBUGBREAK() and terminate the test
        // process before ASSERT_TRUE below ever ran — the crash itself was
        // the bug. Surviving to this point is already the primary assertion.
        Ref<Shader> shader = Shader::Create("BrokenVertexTestShader", kBrokenVertexSrc, kValidFragmentSrc);

        ASSERT_TRUE(shader != nullptr);
        EXPECT_EQ(shader->GetCompilationStatus(), ShaderCompilationStatus::Failed);
        EXPECT_FALSE(shader->IsReady());
        // A failed compile must not hand out a program id that looks usable.
        EXPECT_EQ(shader->GetRendererID(), 0u);
    }

    TEST(ShaderCompileFailureRecovery, BrokenFragmentSourceDoesNotCrashAndReachesFailedStatus)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedDisableShaderCache noCache;

        // Mirrors the vertex-stage case but breaks the fragment stage instead,
        // exercising the other half of the parallel-compile aggregation.
        constexpr const char* kBrokenFragmentSrc = R"(
            #version 450 core
            layout(location = 0) out vec4 o_Color;
            void main()
            {
                o_Color = still_not_a_type(1.0)
            }
        )";

        Ref<Shader> shader = Shader::Create("BrokenFragmentTestShader", kValidVertexSrc, kBrokenFragmentSrc);

        ASSERT_TRUE(shader != nullptr);
        EXPECT_EQ(shader->GetCompilationStatus(), ShaderCompilationStatus::Failed);
        EXPECT_EQ(shader->GetRendererID(), 0u);
    }

    TEST(ShaderCompileFailureRecovery, ValidSourceStillCompilesSuccessfully)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedDisableShaderCache noCache;

        // Sanity check alongside the failure cases above: the fix must not
        // regress the happy path.
        Ref<Shader> shader = Shader::Create("ValidTestShader", kValidVertexSrc, kValidFragmentSrc);

        ASSERT_TRUE(shader != nullptr);
        EXPECT_EQ(shader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
        EXPECT_TRUE(shader->IsReady());
        EXPECT_NE(shader->GetRendererID(), 0u);
    }

    namespace
    {
        constexpr const char* kPointVertexSrc = R"(
            #version 450 core
            void main() { gl_Position = vec4(0.0, 0.0, 0.0, 1.0); gl_PointSize = 1.0; }
        )";

        // GLStateGuard leaves indexed UBOs alone. Creating Tint displaces
        // both slot 13 and the generic binding, even before the first draw.
        struct ScopedTintBinding
        {
            static constexpr GLuint Slot = 13;
            GLint Generic{}, Buffer{};
            GLint64 Start{}, Size{};

            ScopedTintBinding()
            {
                glGetIntegerv(GL_UNIFORM_BUFFER_BINDING, &Generic);
                glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, Slot, &Buffer);
                glGetInteger64i_v(GL_UNIFORM_BUFFER_START, Slot, &Start);
                glGetInteger64i_v(GL_UNIFORM_BUFFER_SIZE, Slot, &Size);
            }

            ~ScopedTintBinding()
            {
                const auto id = static_cast<GLuint>(Buffer);
                if (id != 0 && Size > 0)
                    glBindBufferRange(GL_UNIFORM_BUFFER, Slot, id, Start, Size);
                else
                    glBindBufferBase(GL_UNIFORM_BUFFER, Slot, id);
                OpenGLBlockContract::NoteBufferBound(Slot, id);
                glBindBuffer(GL_UNIFORM_BUFFER, static_cast<GLuint>(Generic));
            }
        };

        void ExpectGreenPoint(Shader& shader)
        {
            // A stale current program could mask a no-op Bind. Start unbound,
            // with a black target, and read the colour supplied by the old UBO.
            GLuint target{}, fbo{}, vao{};
            glCreateTextures(GL_TEXTURE_2D, 1, &target);
            glTextureStorage2D(target, 1, GL_RGBA8, 1, 1);
            glCreateFramebuffers(1, &fbo);
            glNamedFramebufferTexture(fbo, GL_COLOR_ATTACHMENT0, target, 0);
            glCreateVertexArrays(1, &vao);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glBindVertexArray(vao);
            glViewport(0, 0, 1, 1);
            glDisable(GL_SCISSOR_TEST);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_BLEND);
            constexpr std::array<f32, 4> black{};
            glClearBufferfv(GL_COLOR, 0, black.data());
            shader.Unbind();
            shader.Bind();
            GLint bound{};
            glGetIntegerv(GL_CURRENT_PROGRAM, &bound);
            EXPECT_EQ(static_cast<u32>(bound), shader.GetRendererID());
            if (bound != 0)
                glDrawArrays(GL_POINTS, 0, 1);
            std::vector<u8> pixel;
            GLint packBuffer{};
            glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &packBuffer);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            ReadbackRgba8(target, 1, 1, pixel);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(packBuffer));
            EXPECT_EQ(pixel, (std::vector<u8>{ 0, 255, 0, 255 }));
            shader.Unbind();
            glBindVertexArray(0);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glDeleteVertexArrays(1, &vao);
            glDeleteFramebuffers(1, &fbo);
            glDeleteTextures(1, &target);
        }

        // `firstStage` is the #type of the rejected edit's first stage.
        void CheckFailedReload(const char* first, const char* fragment, u64 expectedLinks, const char* firstStage = "vertex")
        {
            ScopedDisableShaderCache noCache;
            ScopedIndexedGLState indexed;
            GLStateGuard guard("ShaderCompileFailureRecovery", GLStateGuard::Policy::Restore);
            const auto path = TempFile("ReloadKeepsProgram.glsl");
            const auto write = [&](const char* source, const char* fs, const char* stage = "vertex")
            {
                std::ofstream out(path, std::ios::binary | std::ios::trunc);
                out << "#type " << stage << "\n"
                    << source << "#type fragment\n"
                    << fs;
            };
            write(kPointVertexSrc, kTintFragmentSrc);
            const auto file = path.generic_string();
            const auto hash = OpenGLShader::ComputeContentHash(file);
            ASSERT_FALSE(hash.empty());
            ShaderLibrary library, empty;
            auto shader = Shader::Create(file);
            ASSERT_NE(shader, nullptr);
            library.Add(shader);
            library.FlushPendingShaders();
            ASSERT_TRUE(shader->IsReady());
            const auto program = shader->GetRendererID();
            const auto handle = shader->GetRHIHandle();
            const auto revision = shader->GetReloadRevision();
            const auto* glShader = static_cast<const OpenGLShader*>(shader.get());
            const auto vulkan = glShader->GetVulkanSPIRV();
            const auto opengl = glShader->GetOpenGLSPIRV();
            auto* registry = shader->GetResourceRegistry();
            ASSERT_EQ(ShaderResourceRegistry::Find(program), registry);
            ASSERT_NE(registry->GetBinding("Tint"), nullptr);
            constexpr std::array<f32, 4> green{ 0.0f, 1.0f, 0.0f, 1.0f };
            ScopedTintBinding restoreTint;
            auto tint = UniformBuffer::Create(sizeof(green), ScopedTintBinding::Slot, "Tint");
            ASSERT_NE(tint, nullptr);
            tint->SetData(green.data(), sizeof(green));
            tint->Unbind();
            registry->SetUniformBuffer("Tint", tint);

            write(first, fragment, firstStage);
            ASSERT_NE(OpenGLShader::ComputeContentHash(file), hash);
            const auto links = ShaderPreparationCounters::Get().Snapshot().ProgramLinks;
            EXPECT_FALSE(shader->Reload());
            EXPECT_EQ(ShaderPreparationCounters::Get().Snapshot().ProgramLinks - links, expectedLinks);
            EXPECT_TRUE(shader->IsReady());
            EXPECT_EQ(shader->GetCompilationStatus(), ShaderCompilationStatus::Ready);
            EXPECT_EQ(shader->GetRendererID(), program);
            EXPECT_EQ(shader->GetRHIHandle(), handle);
            EXPECT_EQ(shader->GetReloadRevision(), revision);
            EXPECT_EQ(glShader->GetVulkanSPIRV(), vulkan);
            EXPECT_EQ(glShader->GetOpenGLSPIRV(), opengl);
            EXPECT_EQ(ShaderResourceRegistry::Find(program), registry);
            EXPECT_EQ(registry->GetBindings().size(), 1u);
            ASSERT_NE(registry->GetBinding("Tint"), nullptr);
            EXPECT_EQ(registry->GetBinding("Tint")->BindingPoint, 13u);
            EXPECT_EQ(registry->GetUniformBuffer("Tint"), tint);
            registry->BindResource("Tint");
            ExpectGreenPoint(*shader);
            tint->Unbind();

            const auto packPath = TempFile("Retained.osp");
            ASSERT_TRUE(ShaderPack::CreateFromLibraries(library, empty, packPath));
            const ShaderPack pack(packPath);
            EXPECT_EQ(pack.GetContentHash(file), hash);
            const auto entry = pack.LoadEntry(file);
            ASSERT_NE(entry, nullptr);
            EXPECT_EQ(entry->Stages.Num(), 2);

            // A compatible repair retains the caller's assignment. Bind it
            // again from an empty slot and draw with the replacement program.
            write(kPointVertexSrc, kTintFragmentSrc);
            ASSERT_TRUE(shader->Reload());
            EXPECT_TRUE(shader->IsReady());
            EXPECT_NE(shader->GetRendererID(), program);
            EXPECT_EQ(shader->GetRHIHandle(), handle);
            EXPECT_EQ(shader->GetReloadRevision(), revision + 1);
            EXPECT_EQ(ShaderResourceRegistry::Find(program), nullptr);
            EXPECT_EQ(ShaderResourceRegistry::Find(shader->GetRendererID()), registry);
            ASSERT_EQ(registry->GetUniformBuffer("Tint"), tint);
            registry->BindResource("Tint");
            ExpectGreenPoint(*shader);
            tint->Unbind();

            // Removing the declaration must still drop its assignment.
            write(kPointVertexSrc, kValidFragmentSrc);
            ASSERT_TRUE(shader->Reload());
            EXPECT_EQ(shader->GetReloadRevision(), revision + 2);
            EXPECT_TRUE(registry->GetBindings().empty());
            EXPECT_EQ(OpenGLShader::ComputeContentHashFromSources(glShader->GetOriginalSourceCode()),
                      OpenGLShader::ComputeContentHash(file));
        }
    } // namespace

    TEST(ShaderCompileFailureRecovery, GraphicsCompileFailureKeepsTheLiveProgram)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        CheckFailedReload(kBrokenVertexSrc, kValidFragmentSrc, 0);
    }

    TEST(ShaderCompileFailureRecovery, GraphicsMissingIncludeKeepsTheLiveProgram)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        CheckFailedReload(kPointVertexSrc, R"(
            #version 450 core
            #include "MissingFeature2132.glsl"
            layout(location = 0) out vec4 o_Color;
            #ifdef FEATURE
            void main() { o_Color = vec4(1.0); }
            #else
            void main() { o_Color = vec4(0.0); }
            #endif
        )",
                          0);
    }

    TEST(ShaderCompileFailureRecovery, GraphicsRepairRegistersAPassOwnedShader)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedDisableShaderCache noCache;
        const auto path = TempFile("PassOwned.glsl");
        const auto write = [&](const char* vertex)
        {
            std::ofstream(path) << "#type vertex\n"
                                << vertex << "#type fragment\n"
                                << kTintFragmentSrc;
        };
        write(kBrokenVertexSrc);
        auto shader = Shader::Create(path.generic_string());
        ASSERT_NE(shader, nullptr);
        ASSERT_EQ(shader->GetCompilationStatus(), ShaderCompilationStatus::Failed);
        auto* registry = shader->GetResourceRegistry();
        ASSERT_NE(registry, nullptr);
        write(kPointVertexSrc);
        ASSERT_TRUE(shader->Reload());
        ASSERT_TRUE(shader->IsReady());
        EXPECT_EQ(shader->GetReloadRevision(), 1u);
        EXPECT_TRUE(registry->IsInitialized());
        EXPECT_EQ(ShaderResourceRegistry::Find(shader->GetRendererID()), registry);
        EXPECT_EQ(registry->GetShader(), shader);
        EXPECT_NE(registry->GetBinding("Tint"), nullptr);
    }

    TEST(ShaderCompileFailureRecovery, GraphicsLinkFailureKeepsTheLiveProgram)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        // Both stages compile alone, and reflection has discovered Tint at a new slot
        // before GL sees the program. A tessellation evaluation stage in a non-separable
        // program with no vertex stage fails LinkProgram (OpenGL 4.6 core, 7.3). Mismatched
        // varying types would not do: Mesa links SPIR-V stages without comparing them.
        CheckFailedReload(R"(
            #version 450 core
            layout(triangles, equal_spacing, ccw) in;
            void main() { gl_Position = vec4(gl_TessCoord, 1.0); }
        )",
                          R"(
            #version 450 core
            layout(std140, binding = 14) uniform Tint { vec4 u_Color; };
            layout(location = 0) out vec4 o_Color;
            void main() { o_Color = u_Color; }
        )",
                          1, "tess_evaluation");
    }

    TEST(ShaderCompileFailureRecovery, MissingComputeIncludeCanBeRepairedByName)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto path = TempFile("BootRepair2132.comp");
        std::ofstream(path) << "#version 460 core\nlayout(local_size_x = 1) in;\n"
                               "#include \"BootOptions2132.glsl\"\nvoid main() {}\n";
        const auto shader = ComputeShader::Create(path.string());
        ASSERT_NE(shader, nullptr);
        EXPECT_FALSE(shader->IsValid());
        EXPECT_EQ(shader->GetRendererID(), 0u);
        EXPECT_EQ(shader->GetReloadRevision(), 0u);

        auto matches = ShaderRegistry::Get().FindComputeShaders(shader->GetName());
        ASSERT_EQ(matches.size(), 1u);
        ASSERT_EQ(matches.front(), shader);
        std::ofstream(TempFile("BootOptions2132.glsl")) << "#define BOOT_OPTION 1\n";
        ASSERT_TRUE(matches.front()->Reload());
        EXPECT_TRUE(shader->IsValid());
        EXPECT_NE(shader->GetRendererID(), 0u);
        EXPECT_EQ(shader->GetReloadRevision(), 1u);
    }

    // A broken edit saved during a live session must not take a compute pass
    // offline: Reload used to delete the working program before compiling the
    // edit, so a typo left the shader invalid (snow, wind, HZB gone) until the
    // file was fixed. The previous program now stays live until a rebuild
    // succeeds.
    TEST(ShaderCompileFailureRecovery, AComputeShaderKeepsItsProgramWhenAReloadFails)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto path = TempFile("ReloadKeepsProgram.comp");
        const auto write = [&](const char* body)
        {
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            out << "#version 460 core\nlayout(local_size_x = 1) in;\n"
                   "layout(std430, binding = 0) buffer Out { uint v[]; };\n"
                << body;
        };
        write("void main() { v[0] = 7u; }\n");
        Ref<ComputeShader> shader = ComputeShader::Create(path.string());
        ASSERT_TRUE(shader && shader->IsValid());
        const u32 liveProgram = shader->GetRendererID();
        ASSERT_NE(liveProgram, 0u);

        write("void main() { v[0] = undeclaredIdentifier; }\n");
        EXPECT_FALSE(shader->Reload());
        EXPECT_TRUE(shader->IsValid()) << "a failed reload left the compute shader without a program";
        EXPECT_EQ(shader->GetRendererID(), liveProgram) << "a failed reload replaced the live program";
        // The revision a history built from this program's output watches (#2091).
        EXPECT_EQ(shader->GetReloadRevision(), 0u) << "a failed reload must not count as a replacement";

        write("void main() { v[0] = 9u; }\n");
        EXPECT_TRUE(shader->Reload());
        EXPECT_TRUE(shader->IsValid());
        EXPECT_NE(shader->GetRendererID(), liveProgram) << "a successful reload must swap in the new program";
        EXPECT_EQ(shader->GetReloadRevision(), 1u);
    }
} // namespace OloEngine::Tests
