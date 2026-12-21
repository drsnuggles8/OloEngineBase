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

#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/ShaderDebugUtils.h"
#include "OloEngine/Renderer/ShaderResourceRegistry.h"
#include "Platform/OpenGL/OpenGLShader.h"

#include "TestTempDir.h"

#include <gtest/gtest.h>

#include <fstream>
#include <span>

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

        write("void main() { v[0] = 9u; }\n");
        EXPECT_TRUE(shader->Reload());
        EXPECT_TRUE(shader->IsValid());
        EXPECT_NE(shader->GetRendererID(), liveProgram) << "a successful reload must swap in the new program";
    }
} // namespace OloEngine::Tests
