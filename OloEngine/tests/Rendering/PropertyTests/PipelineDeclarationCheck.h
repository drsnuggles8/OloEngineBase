// =============================================================================
// PipelineDeclarationCheck.h
//
// Cross-test guard for PASS DRAW DECLARATIONS (issue #1669).
//
// The rule: a render pass declares, in its Setup(), every pipeline it draws
// with (RGBuilder::DeclareDraw / DeclareContentDraws), so the pipeline can be
// requested before its first draw from the declaration alone. A pass that draws
// without declaring still renders correctly on any machine whose manifest
// happens to remember the pipeline, and hitches on every machine that does not,
// which is exactly the failure a test on a developer's warm box cannot see.
//
// So the check does not live in one test. In the `--olo-rhi=vulkan` process this
// listener watches the backend's undeclared-draw counter across EVERY test: a
// test during which a draw recorded inside a render-graph pass used a pipeline
// no declaration requested FAILS, at its own source location, naming the pass,
// the shader and the targets. Every scene suite that runs in that process
// (OloEngine/tests/vulkan_scene_filter.txt and the hardware-only entries) is
// therefore an enforcement test for the passes and content it exercises:
// water, terrain, voxels, grooms, clouds, every post effect, every path.
//
// The OpenGL process has no pipeline objects and nothing to count; the listener
// is inert there.
//
// A test that provokes an undeclared draw ON PURPOSE (the negative control of
// this very check) holds a ScopedExpectUndeclaredDraws for its duration.
//
// COLD PER TEST. With OLO_PSO_COLD_PER_TEST=1 in the environment (the ctest
// entry OloEngine-Tests_VulkanSceneColdPerTest, hardware only) every test also
// starts as a first session does, with no created pipeline and no manifest,
// and fails when a draw creates a pipeline nobody requested, inside a pass or
// outside one. Over the scene suites that is one cold-start cell per content
// class they render.
// =============================================================================
#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Renderer/PipelineReadiness.h"

#include <initializer_list>
#include <string>

namespace OloEngine::Tests::PipelineDeclarationCheck
{
    /// Undeclared draws counted by the backend since the process started; no
    /// counter reset or cold restart clears it. 0 outside the Vulkan process.
    [[nodiscard]] u64 UndeclaredDrawCount();

    /// The undeclared draws the backend can still name (the first 64 since the
    /// names were last cleared).
    [[nodiscard]] TArray<PipelineUndeclaredDraw> UndeclaredDraws();

    /// "pass 'X' drew 'Shader' into <targets>" per line, for a failure message.
    [[nodiscard]] std::string Describe(const TArray<PipelineUndeclaredDraw>& draws);

    /// Installs the listener. Call once from main(), after
    /// TestRenderBackend::SelectFromOptions. Idempotent.
    void RegisterListener();

    /// Tests that drew an undeclared pipeline so far this run (each one failed).
    [[nodiscard]] u32 FailureCount();

    /// For the duration of this object the running test may record undeclared
    /// draws without failing: it is provoking them to prove they are counted.
    class ScopedExpectUndeclaredDraws
    {
      public:
        ScopedExpectUndeclaredDraws();
        ~ScopedExpectUndeclaredDraws();
        ScopedExpectUndeclaredDraws(const ScopedExpectUndeclaredDraws&) = delete;
        ScopedExpectUndeclaredDraws& operator=(const ScopedExpectUndeclaredDraws&) = delete;
    };

    /// The running test draws with a shader of its own into a target of its
    /// own, outside the engine: a pipeline nobody could have requested. In the
    /// cold-per-test mode each name listed accounts for ONE never-requested
    /// pipeline of a shader with that name (list a name twice for two); any
    /// other never-requested pipeline, a second one of the same name included,
    /// still fails the test.
    class ScopedTestOwnedDraws
    {
      public:
        explicit ScopedTestOwnedDraws(std::initializer_list<const char*> shaderNames);
        ScopedTestOwnedDraws(const ScopedTestOwnedDraws&) = delete;
        ScopedTestOwnedDraws& operator=(const ScopedTestOwnedDraws&) = delete;
    };
} // namespace OloEngine::Tests::PipelineDeclarationCheck
