#pragma once

// -----------------------------------------------------------------------------
// Absolute paths only the build knows: the editor's asset root, and the binaries
// some tests start.
//
// They differ in every worktree, so CMake compiles TestPaths.cpp alone with them.
// As definitions on the whole target they were part of every test TU's command
// line: a TU that expanded one was compiled again in every worktree, and the rest
// got no direct hit from the shared compiler cache. That was most of a fresh
// worktree's first test build (docs/analysis/build-layers-and-rebuilds-1574.md).
//
// A new per-worktree path goes here and into TestPaths.cpp's definitions in
// OloEngine/tests/CMakeLists.txt. The configure step refuses one on the target.
// -----------------------------------------------------------------------------

namespace OloEngine::Tests::Paths
{
    /// `<repo>/OloEditor`. Tests resolve repository files from it, never from the
    /// working directory, which some fixtures change (ADR 0003).
    [[nodiscard]] const char* EditorRoot();

    /// This test binary.
    [[nodiscard]] const char* TestBinary();

    /// The code generator the build runs.
    [[nodiscard]] const char* HeaderTool();

    /// The shipped programs. Empty when this configuration does not have the target.
    [[nodiscard]] const char* ServerApp();
    [[nodiscard]] const char* EditorApp();
    [[nodiscard]] const char* RuntimeApp();
    [[nodiscard]] const char* ControlApp();
} // namespace OloEngine::Tests::Paths

#define OLO_TEST_EDITOR_ROOT (::OloEngine::Tests::Paths::EditorRoot())
