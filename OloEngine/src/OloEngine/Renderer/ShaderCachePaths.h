#pragma once

#include <filesystem>
#include <fstream>

namespace OloEngine::ShaderCachePaths
{
    // A package can supply the same content-addressed stages as the
    // writable cache. Never write into the install. Only the GL backend can
    // authorize a driver-specific binary, after comparing the driver stamp.
    [[nodiscard]] std::ifstream OpenStage(const std::filesystem::path& path, std::ios::openmode mode);
    [[nodiscard]] std::filesystem::path PackagedPath(const std::filesystem::path& path);

    // Root of the on-disk shader cache tree, shared by every backend (OpenGL
    // GL-tier SPIR-V/GLSL, the Vulkan SPIR-V tier, and the machine-local
    // GL program-binary / VkPipelineCache blobs — each backend appends its
    // own subdirectory).
    //
    // Overridable via the OLO_SHADER_CACHE_DIR environment variable; defaults
    // to %LOCALAPPDATA%\OloEngine\ShaderCache. Deliberately OUTSIDE any
    // worktree's source tree (issue #906): every worktree on this machine
    // then shares one warm cache instead of each paying its own cold
    // ~139-shader compile on first launch. This is only safe because the
    // cache entries are content-addressed — see OpenGLShader.cpp's per-tier
    // hashing — a mtime-keyed cache relocated here would invalidate the
    // shared store for every OTHER worktree on every checkout.
    [[nodiscard("Store this!")]] const std::filesystem::path& Root();
} // namespace OloEngine::ShaderCachePaths
