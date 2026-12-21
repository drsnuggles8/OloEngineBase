#include "OloEnginePCH.h"
#include "OloEngine/Core/LaunchProgress.h"
#include "Platform/OpenGL/OpenGLShader.h"
#include "Platform/OpenGL/OpenGLBlockContract.h"
#include "Platform/OpenGL/OpenGLContext.h"
#include "Platform/OpenGL/OpenGLDebug.h"
#include "Platform/OpenGL/OpenGLProgramBinaryCache.h"
#include "Platform/OpenGL/OpenGLUtilities.h"
#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Core/Hash.h"
#include "OloEngine/Core/Timer.h"
#include "OloEngine/Renderer/PipelineReadiness.h"
#include "OloEngine/Renderer/ShaderCachePaths.h"
#include "OloEngine/Renderer/ShaderSourceScan.h"
#include "OloEngine/Renderer/Commands/FrameResourceManager.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/Debug/ShaderDebugger.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/RHI/RHIDescriptorHeap.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/ShaderRegistry.h"
#include "OloEngine/Task/ParallelFor.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstring>
#include <glad/gl.h>
#include <glm/gtc/type_ptr.hpp>
#include <shaderc/shaderc.hpp>
#include "OloEngine/Core/DebugLevers.h"

#include <spirv_cross/spirv_cross.hpp>
#include <spirv_cross/spirv_glsl.hpp>

#include <fstream>
#include <format>
#include <mutex>
#include <optional>
#include <utility>
#include <filesystem>
#include <sstream>
#include <unordered_set>
#include <chrono>

#include <atomic>

// GL_COMPLETION_STATUS_ARB / KHR — same token value
#ifndef GL_COMPLETION_STATUS_ARB
#define GL_COMPLETION_STATUS_ARB 0x91B1
#endif

namespace OloEngine
{
    namespace
    {
        // Helper function to convert OpenGL shader stage to our enum.
        // Moved here from ShaderDebugger.h (#691): that header is
        // graphics-API-neutral now and cannot name GLenum, and this file is
        // the helper's one caller. [[maybe_unused]] because the only use is
        // inside OLO_SHADER_SET_SOURCE, which compiles away outside OLO_DEBUG.
        [[maybe_unused]] ShaderDebugger::ShaderStage GLStageToShaderStage(GLenum stage)
        {
            switch (stage)
            {
                case GL_VERTEX_SHADER:
                    return ShaderDebugger::ShaderStage::Vertex;
                case GL_FRAGMENT_SHADER:
                    return ShaderDebugger::ShaderStage::Fragment;
                case GL_GEOMETRY_SHADER:
                    return ShaderDebugger::ShaderStage::Geometry;
                case GL_COMPUTE_SHADER:
                    return ShaderDebugger::ShaderStage::Compute;
                default:
                    return ShaderDebugger::ShaderStage::Vertex;
            }
        }
    } // namespace

    namespace Utils
    {
        // The whole-identifier, comment-skipping token scan and its two ASCII
        // predicates moved to Renderer/ShaderSourceScan.h when the Vulkan backend
        // started asking the same question of the same sources (ADR 0011
        // amendment (96)): the GL route looks for `OLO_BINDLESS`, the Vulkan one
        // for `OLO_MATERIAL_VULKAN_HEAP_READER`, and two copies of the scanner is
        // how the two backends would come to disagree about what a shader is.
        // Re-exported under these names so every call site below is unchanged.
        using ShaderSourceScan::IsAsciiSpace;
        using ShaderSourceScan::IsIdentifierChar;
        using ShaderSourceScan::MentionsOutsideComments;

        // Does this fragment source declare a G-BUFFER OUTPUT?
        //
        // The bindless route has no SPIR-V, so `Reflect()` never runs and cannot
        // set `m_IsDeferredCapable` from SPIRV-Cross's `stage_outputs`. This reads
        // the same fact off the source. It must mirror Reflect()'s criteria — a
        // name starting with `o_GBuffer`, or one of the three sentinels — because
        // a shader classified differently by the two routes would render through a
        // different bucket depending only on whether the heap is on (issue #691).
        //
        // It matches a DECLARATION, not a mention: the name must be the declared
        // identifier of an `out` statement. Scanning for the bare name would also
        // fire on a shader that merely SAMPLES a G-Buffer target — DeferredLighting
        // reads `gAlbedo` — and would misclassify a consumer as a producer.
        [[nodiscard]] static bool DeclaresGBufferOutput(std::string_view source, std::string_view prefix,
                                                        std::span<const std::string_view> sentinels)
        {
            for (sizet lineStart = 0; lineStart < source.size();)
            {
                const sizet lineEnd = std::min(source.find('\n', lineStart), source.size());
                const std::string_view line = source.substr(lineStart, lineEnd - lineStart);
                lineStart = lineEnd + 1u;

                // Strip a line comment so `// writes o_GBufferAlbedo` cannot match.
                const std::string_view code = line.substr(0, std::min(line.find("//"), line.size()));

                // An `out` declaration, as a whole word — not `layout`, not `output`.
                sizet outPos = code.find("out ");
                bool isDeclaration = false;
                while (outPos != std::string_view::npos)
                {
                    const bool leftOk = (outPos == 0) || !IsIdentifierChar(code[outPos - 1]);
                    if (leftOk)
                    {
                        isDeclaration = true;
                        break;
                    }
                    outPos = code.find("out ", outPos + 1u);
                }
                if (!isDeclaration)
                {
                    continue;
                }

                // The declared name is the last identifier before the ';'.
                const sizet semi = code.find(';', outPos);
                if (semi == std::string_view::npos)
                {
                    continue;
                }
                sizet nameEnd = semi;
                while (nameEnd > outPos && IsAsciiSpace(code[nameEnd - 1]))
                {
                    --nameEnd;
                }
                sizet nameStart = nameEnd;
                while (nameStart > outPos && IsIdentifierChar(code[nameStart - 1]))
                {
                    --nameStart;
                }
                const std::string_view name = code.substr(nameStart, nameEnd - nameStart);
                if (name.empty())
                {
                    continue;
                }

                if (name.starts_with(prefix))
                {
                    return true;
                }
                for (const std::string_view sentinel : sentinels)
                {
                    if (name == sentinel)
                    {
                        return true;
                    }
                }
            }
            return false;
        }

        static std::atomic<bool> s_DisableShaderCache{ false }; // Debug flag to disable shader caching

        // Debug API to control shader cache (exposed for external use)
        void SetDisableShaderCache(bool disable)
        {
            s_DisableShaderCache.store(disable, std::memory_order_relaxed);
        }

        bool IsShaderCacheDisabled()
        {
            return s_DisableShaderCache.load(std::memory_order_relaxed);
        }

        static GLenum ShaderTypeFromString(std::string_view type)
        {
            if (type == "vertex")
            {
                return GL_VERTEX_SHADER;
            }
            if ((type == "fragment") || (type == "pixel"))
            {
                return GL_FRAGMENT_SHADER;
            }
            if ((type == "tess_control") || (type == "tesscontrol"))
            {
                return GL_TESS_CONTROL_SHADER;
            }
            if ((type == "tess_evaluation") || (type == "tesseval"))
            {
                return GL_TESS_EVALUATION_SHADER;
            }
            // (mesh/task never reach here: PreProcess rejects those markers
            // and fails the whole load before consulting this map — #813.)
            OLO_CORE_ERROR("Unknown shader type: '{0}' (length: {1})", std::string(type), type.length());
            return 0;
        }

        [[nodiscard("Store this!")]] static shaderc_shader_kind GLShaderStageToShaderC(const GLenum stage)
        {
            switch (stage)
            {
                case GL_VERTEX_SHADER:
                {
                    return shaderc_glsl_vertex_shader;
                }
                case GL_FRAGMENT_SHADER:
                {
                    return shaderc_glsl_fragment_shader;
                }
                case GL_TESS_CONTROL_SHADER:
                {
                    return shaderc_glsl_tess_control_shader;
                }
                case GL_TESS_EVALUATION_SHADER:
                {
                    return shaderc_glsl_tess_evaluation_shader;
                }
            }
            OLO_CORE_ASSERT(false);
            return static_cast<shaderc_shader_kind>(0);
        }

        [[nodiscard("Store this!")]] static const char* GLShaderStageToString(const GLenum stage)
        {
            switch (stage)
            {
                case GL_VERTEX_SHADER:
                {
                    return "GL_VERTEX_SHADER";
                }
                case GL_FRAGMENT_SHADER:
                {
                    return "GL_FRAGMENT_SHADER";
                }
                case GL_TESS_CONTROL_SHADER:
                {
                    return "GL_TESS_CONTROL_SHADER";
                }
                case GL_TESS_EVALUATION_SHADER:
                {
                    return "GL_TESS_EVALUATION_SHADER";
                }
            }
            OLO_CORE_ASSERT(false);
            return "Unknown";
        }

        // Relocated out of the source tree behind OLO_SHADER_CACHE_DIR (issue
        // #906) — every worktree on this machine now shares one cache instead
        // of each carrying its own "assets/cache/shader/opengl". No longer
        // depends on "assets/" existing, which removes a nullptr-returning
        // path that every caller below dereferenced unconditionally.
        [[nodiscard("Store this!")]] static std::filesystem::path GetCacheDirectory()
        {
            return ShaderCachePaths::Root() / "opengl";
        }

        static void CreateCacheDirectoryIfNeeded()
        {
            // Non-throwing overloads (issue #906 review): the root can now be
            // a user-supplied OLO_SHADER_CACHE_DIR or %LOCALAPPDATA%, either
            // of which can be on an inaccessible/read-only volume — that must
            // degrade to "no cache this session", not abort shader creation.
            const std::filesystem::path cacheDirectory = GetCacheDirectory();
            std::error_code ec;
            if (!std::filesystem::exists(cacheDirectory, ec))
            {
                std::filesystem::create_directories(cacheDirectory, ec);
                if (ec)
                {
                    OLO_CORE_WARN("Could not create shader cache directory '{0}': {1} — shaders will "
                                  "compile without a cache this session.",
                                  cacheDirectory.string(), ec.message());
                }
            }
        }

        // ---------------------------------------------------------------
        // Content-addressed cache keys (issue #906).
        //
        // `git worktree add` checks files out with the checkout's OWN mtime,
        // so a byte-identical shader in a fresh worktree always looks newer
        // than any pre-existing cache entry — an mtime-keyed cache can never
        // hit across worktrees. Hashing the preprocessed source (includes
        // already resolved) together with every compiler option that affects
        // the output makes the cache key exact: two inputs that hash the same
        // ARE the same, so a hit needs no staleness check at all, and a
        // hand-changed option below is invisible to nobody — it changes the
        // descriptor string, which changes the hash, which changes the
        // filename.
        // ---------------------------------------------------------------

        [[nodiscard("Store this!")]] static std::string HashHex(std::initializer_list<std::string_view> parts)
        {
            u64 hash = Hash::FNV1a64OffsetBasis;
            for (const std::string_view part : parts)
            {
                hash = Hash::FNV1a64(part.data(), part.size(), hash);
            }
            return std::format("{:016x}", hash);
        }

        // Same as HashHex, but the primary input is raw SPIR-V words rather
        // than text — used by the cross-compile tier, whose input is the
        // Vulkan tier's OUTPUT, not GLSL source.
        [[nodiscard("Store this!")]] static std::string HashHexBytes(const TArray<u32>& words, std::initializer_list<std::string_view> extraParts)
        {
            u64 hash = Hash::FNV1a64(words.GetData(), words.Num() * sizeof(u32));
            for (const std::string_view part : extraParts)
            {
                hash = Hash::FNV1a64(part.data(), part.size(), hash);
            }
            return std::format("{:016x}", hash);
        }

        // Content hash for the machine-local program-binary tier (issue #906).
        // The GL program binary itself is driver-produced and not portable, but
        // the KEY still needs to be content-addressed rather than mtime-based —
        // otherwise a shared cache directory (ShaderCachePaths::Root()) would
        // hit the exact same cross-worktree mtime problem one tier up. Stage
        // order is sorted first: unordered_map iteration order is unspecified,
        // and the hash must be reproducible run to run.
        [[nodiscard("Store this!")]] static std::string HashHexSpirvMap(const std::unordered_map<GLenum, TArray<u32>>& spirvMap)
        {
            std::vector<GLenum> stages;
            stages.reserve(spirvMap.size());
            for (const auto& [stage, data] : spirvMap)
            {
                stages.push_back(stage);
            }
            std::ranges::sort(stages);

            u64 hash = Hash::FNV1a64OffsetBasis;
            for (const GLenum stage : stages)
            {
                hash = Hash::FNV1a64(&stage, sizeof(stage), hash);
                const auto& data = spirvMap.at(stage);
                hash = Hash::FNV1a64(data.GetData(), data.Num() * sizeof(u32), hash);
            }
            return std::format("{:016x}", hash);
        }

        // Same as HashHexSpirvMap, for the bindless raw-GLSL route (issue #906)
        // — it has no SPIR-V at all (glslang rejects GL_ARB_bindless_texture
        // when generating SPIR-V), so its program-binary cache key is hashed
        // straight from the preprocessed GLSL text per stage instead.
        [[nodiscard("Store this!")]] static std::string HashHexSourceMap(const std::unordered_map<GLenum, std::string>& sources)
        {
            std::vector<GLenum> stages;
            stages.reserve(sources.size());
            for (const auto& [stage, source] : sources)
            {
                stages.push_back(stage);
            }
            std::ranges::sort(stages);

            u64 hash = Hash::FNV1a64OffsetBasis;
            for (const GLenum stage : stages)
            {
                hash = Hash::FNV1a64(&stage, sizeof(stage), hash);
                const auto& source = sources.at(stage);
                hash = Hash::FNV1a64(source.data(), source.size(), hash);
            }
            return std::format("{:016x}", hash);
        }

        // A shared cache directory (issue #906) can hand a reader a truncated
        // or non-word-aligned file — an interrupted write is now plausible in
        // a way it wasn't for a per-worktree cache. Validate BEFORE resizing:
        // `size / sizeof(u32)` truncates towards zero, so a non-aligned size
        // previously under-allocated the vector while the matching
        // `in.read(data(), size)` still wrote the full (larger) byte count —
        // a heap buffer overflow, not just a bad read. Treat any rejected
        // file as a cache miss, never a crash (caught in review).
        [[nodiscard]] static bool TryReadSpirvCacheFile(std::ifstream& in, TArray<u32>& out)
        {
            in.seekg(0, std::ios::end);
            const std::streamoff size = in.tellg();
            in.seekg(0, std::ios::beg);

            if (size <= 0 || size % static_cast<std::streamoff>(sizeof(u32)) != 0)
            {
                return false;
            }

            if (size / static_cast<std::streamoff>(sizeof(u32)) > std::numeric_limits<i32>::max())
            {
                return false;
            }
            out.SetNum(static_cast<i32>(size / static_cast<std::streamoff>(sizeof(u32))));
            in.read(reinterpret_cast<char*>(out.GetData()), size);
            if (!in)
            {
                return false;
            }
            ShaderPreparationCounters::Get().AddSpirvCacheHit(); // #1345: a stage that skipped its compile
            return true;
        }

        // Cross-shader parallel prepare (issue #907) means the content-
        // addressed cache key (source/SPIR-V bytes + options + stage) can
        // collide ACROSS shader files, not just across stages of one shader:
        // two different .glsl files whose preprocessed stage text is byte-
        // identical (e.g. a shared vertex stage across several *_GBuffer_*
        // variants) hash to the SAME cache path, and PrepareBatch's outer
        // ParallelFor can now have two different worker threads writing it
        // at once — impossible before this PR, when ParallelFor only ever
        // ran across one shader's own 1-2 stages (which differ in the
        // hashed stage name, so never collided). A plain std::ofstream
        // write is then observable half-written by a concurrent reader.
        // FileSystem::WriteFileAtomically writes a writer-unique temporary and
        // renames it into place, so a reader only ever sees a complete file or none.
        static void WriteSpirvCacheFileAtomic(const std::filesystem::path& target, const TArray<u32>& words)
        {
            const std::span<const u8> bytes(reinterpret_cast<const u8*>(words.GetData()), words.Num() * sizeof(u32));
            // A cache: a failed write (logged by the helper) costs a recompile on
            // the next run and nothing else, so there is nothing more to do here.
            // The parent is created here: a source-string shader (the warmup boot
            // shader is the first one built) writes before any file-backed shader
            // has run CreateCacheDirectoryIfNeeded, so an empty cache root failed
            // its first writes and recompiled them on every launch.
            AtomicWriteOptions options;
            options.CreateParentDirectories = true;
            if (!FileSystem::WriteFileAtomically(target, bytes, options))
                return;
        }

        // Applies the SPIR-V tier's shaderc options AND describes them as text
        // in one place — the description is hashed into the cache key, so
        // there is no second place that can fall out of sync with the actual
        // compile (the acceptance-criteria concern in issue #906: changing an
        // option below must invalidate affected entries without a manual
        // cache delete).
        class VulkanTierOptions
        {
          public:
            static void Apply(shaderc::CompileOptions& options)
            {
                options.SetTargetEnvironment(shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
                options.SetPreserveBindings(true);
                options.SetAutoBindUniforms(false);
                options.SetGenerateDebugInfo();
                options.SetOptimizationLevel(shaderc_optimization_level_performance);
                // Suppress warnings: shaderc's message parser asserts on malformed
                // glslang warning strings (message.cc line 240). Warnings are
                // informational and must not crash the engine.
                options.SetSuppressWarnings();
            }

            [[nodiscard("Store this!")]] static std::string_view Descriptor()
            {
                return "env=vulkan1.2;preserve_bindings=1;auto_bind_uniforms=0;"
                       "debug_info=1;opt=performance;suppress_warnings=1";
            }
        };

        // Bump whenever CreateProgramFromRawGLSL's patch logic changes (the
        // `kPrologue` text or the `kVulkanBuiltinShims` substitution table) —
        // that route's program-binary cache key hashes the RAW pre-patch
        // source (issue #906), since there is no SPIR-V tier to key from
        // instead, so a patch-logic-only change is otherwise invisible to the
        // key and would silently keep serving binaries built from the old
        // patch (caught in review).
        constexpr std::string_view kBindlessPatchVersion = "bindless-patch-v2";

        // Mirrors VulkanTierOptions above for the SPIRV-Cross → GLSL → OpenGL
        // SPIR-V tier (CompileOrGetOpenGLBinaries): the cross-compiler options
        // (glslOptions) AND the re-compile options both affect the cached
        // bytes, so both are in the descriptor.
        class OpenGLTierOptions
        {
          public:
            [[nodiscard("Store this!")]] static std::string_view Descriptor()
            {
                return "cross:version=450;es=0;vulkan_semantics=0;separate_shader_objects=0;"
                       "enable_420pack=1;emit_ubo_as_plain_uniforms=0;"
                       "require_ext=GL_ARB_separate_shader_objects|"
                       "recompile:env=opengl4.5;preserve_bindings=1;suppress_warnings=1";
            }
        };

        [[nodiscard("Store this!")]] static const char* GLShaderStageCachedOpenGLFileExtension(const u32 stage)
        {
            switch (stage)
            {
                case GL_VERTEX_SHADER:
                {
                    return ".cached_opengl.vert";
                }
                case GL_FRAGMENT_SHADER:
                {
                    return ".cached_opengl.frag";
                }
                case GL_TESS_CONTROL_SHADER:
                {
                    return ".cached_opengl.tesc";
                }
                case GL_TESS_EVALUATION_SHADER:
                {
                    return ".cached_opengl.tese";
                }
            }
            OLO_CORE_ASSERT(false);
            return "";
        }

        // The shaderc TARGET ENV is part of the filename (ADR 0011 §3(b),
        // #691): tier 1 is a SHARED artefact — the GL path
        // cross-compiles this SPIR-V through SPIRV-Cross, while the Vulkan
        // backend consumes its own tier compiled against a newer env
        // (".cached_vulkan14.*", VulkanShader). Encoding the env makes the two
        // consumers independent: bumping either is a local decision, and a
        // vulkan_1_2 blob can never be mistaken for a vulkan_1_4 one. The GL
        // path keeps vulkan_1_2 (the env the SPIRV-Cross round-trip is
        // validated against — see tests/Fuzzing/FuzzSpirvCross.cpp).
        // Renaming from ".cached_vulkan.*" invalidates existing caches once;
        // that cold start is an accepted §3 consequence.
        [[nodiscard("Store this!")]] static const char* GLShaderStageCachedVulkanFileExtension(const u32 stage)
        {
            switch (stage)
            {
                case GL_VERTEX_SHADER:
                {
                    return ".cached_vulkan12.vert";
                }
                case GL_FRAGMENT_SHADER:
                {
                    return ".cached_vulkan12.frag";
                }
                case GL_TESS_CONTROL_SHADER:
                {
                    return ".cached_vulkan12.tesc";
                }
                case GL_TESS_EVALUATION_SHADER:
                {
                    return ".cached_vulkan12.tese";
                }
            }
            OLO_CORE_ASSERT(false);
            return "";
        }

        static bool IsAmdGpu()
        {
            const auto* const vendor = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
            return std::strstr(vendor, "ATI") != nullptr || std::strstr(vendor, "AMD") != nullptr;
        }

        // ONE ROUTE DECISION FOR AN AMD DRIVER, read by the load and by Reload
        // alike (#1516). A Mesa before 23.5.2 cannot take the SPIR-V route, so
        // its programs compile the cross-compiled GLSL text; a newer one takes
        // glShaderBinary like every other driver. Reload used to send every
        // AMD program down the text route whatever the version, so a reload on
        // radeonsi swapped Mesa's SPIR-V frontend for its GLSL one and the frame
        // moved in the last bits at every edge. The version parse is
        // OpenGLShader::AmdGlVersionTakesGlslTextRoute.
        [[nodiscard]] bool AmdDriverTakesGlslTextRoute()
        {
            static const bool s_TextRoute = IsAmdGpu() && OpenGLShader::AmdGlVersionTakesGlslTextRoute(
                                                              reinterpret_cast<const char*>(glGetString(GL_VERSION)));
            return s_TextRoute;
        }
    } // namespace Utils

    bool OpenGLShader::AmdGlVersionTakesGlslTextRoute(const std::string_view glVersion)
    {
        constexpr std::string_view kMesa = "Mesa ";
        const sizet mesa = glVersion.find(kMesa);
        const sizet lastSpace = glVersion.rfind(' ');
        sizet start = std::string_view::npos;
        if (mesa != std::string_view::npos)
        {
            start = mesa + kMesa.size();
        }
        else if (lastSpace != std::string_view::npos)
        {
            start = lastSpace + 1;
        }

        std::array<int, 3> version{};
        sizet parsed = 0;
        if (start != std::string_view::npos)
        {
            const char* cursor = glVersion.data() + start;
            const char* const end = glVersion.data() + glVersion.size();
            while (parsed < version.size() && cursor != end && std::isdigit(static_cast<unsigned char>(*cursor)) != 0)
            {
                const auto [next, error] = std::from_chars(cursor, end, version[parsed]);
                if (error != std::errc{})
                {
                    break;
                }
                ++parsed;
                cursor = next;
                if (cursor == end || *cursor != '.')
                {
                    break;
                }
                ++cursor;
            }
        }
        if (parsed == 0)
        {
            OLO_CORE_ERROR("Could not find driver version in string: '{0}'; AMD programs take the GLSL text route",
                           glVersion);
            return true;
        }
        return version < std::array<int, 3>{ 23, 5, 2 };
    }

    namespace
    {
        // OLO_GL_SHADERS_FROM_GLSL_MATCH: does `path` fall in the forced lever's
        // narrowed set (every path when the list is unset or empty)?
        [[nodiscard]] bool MatchesGlslRouteFilter(const std::string& path)
        {
            const std::optional<std::string> match = Levers::GLShadersFromGlslMatch();
            if (!match.has_value() || match->empty())
            {
                return true;
            }
            sizet begin = 0;
            while (begin <= match->size())
            {
                const sizet end = std::min(match->find(',', begin), match->size());
                const std::string token = match->substr(begin, end - begin);
                if (!token.empty() && path.find(token) != std::string::npos)
                {
                    return true;
                }
                begin = end + 1;
            }
            return false;
        }

        // THE GLSL TEXT ROUTE'S OPT-IN, outside comments for the reason
        // WantsBindlessVariant gives: a shader that names the token in prose must
        // not change route.
        [[nodiscard]] bool NamesGlslRoute(const std::unordered_map<GLenum, std::string>& sources)
        {
            return std::ranges::any_of(sources, [](const auto& entry)
                                       { return Utils::MentionsOutsideComments(entry.second, "OLO_GL_GLSL_ROUTE"); });
        }
    } // namespace

    bool OpenGLShader::TakesGlslTextRoute() const
    {
        switch (Levers::GLShadersFromGlsl())
        {
            case Levers::Tristate::On:
                return MatchesGlslRouteFilter(GetFilePath());
            case Levers::Tristate::Off:
                return false;
            case Levers::Tristate::Unset:
                break;
        }
        return m_WantsGlslRoute;
    }

    OpenGLShader::OpenGLShader(const std::string& filepath)
        : m_FilePath(filepath)
    {
        OLO_PROFILE_FUNCTION();

        PrepareCPU();
        FinalizeGL();
    }

    OpenGLShader::OpenGLShader(PrepareTag, const std::string& filepath)
        : m_FilePath(filepath)
    {
        OLO_PROFILE_FUNCTION();

        // See m_SkipNestedParallelism's declaration: this constructor only
        // ever runs inside PrepareBatch()'s outer ParallelFor across
        // shaders, where per-shader inner stage parallelism is redundant
        // scheduling overhead rather than real speedup.
        m_SkipNestedParallelism = true;
        PrepareCPU();
        // The outer ParallelFor's task ends when this constructor returns.
        // Every later compile on this object — FinalizeGL()'s declined-
        // bindless recompile, Reload() — runs with no outer parallelism to
        // avoid oversubscribing, so it must be free to use the inner stage
        // ParallelFor again. Without this the flag stayed true for the
        // object's whole lifetime, silently forcing every future reload of
        // a batch-loaded shader to compile its stages single-threaded.
        m_SkipNestedParallelism = false;
    }

    // CPU-only compile (issue #907): everything the old single-phase
    // constructor did up to its first GL call. No glXxx here — this is what
    // makes it safe to run PrepareBatch() across many shaders in parallel on
    // worker threads. See FinalizeGL() below for the GL half.
    void OpenGLShader::PrepareCPU()
    {
        OLO_PROFILE_FUNCTION();

        m_CompilationStatus = ShaderCompilationStatus::Pending;

        Utils::CreateCacheDirectoryIfNeeded();
        const auto source = ReadFile(GetFilePath()).value_or("");

        const auto shaderSources = PreProcess(source);

        // Make this shader reloadable BY NAME regardless of who owns it — a
        // ShaderLibrary or a render pass member (issue #607). Registered before
        // the compile so a shader whose GLSL is broken at boot can still be
        // fixed on disk and reloaded over MCP instead of needing a restart.
        // ShaderRegistry is mutex-protected, so this is safe from a worker
        // thread too (issue #907).
        if (!m_IsReloadCandidate)
        {
            m_Name = Shader::NameFromFilePath(GetFilePath());
            ShaderRegistry::Get().RegisterShader(GetName(), this);
            OLO_SHADER_COMPILATION_START(GetName(), GetFilePath());
        }
        m_CompileTimer.Reset();

        OLO_CORE_INFO("Compiling shader '{}' from '{}'", GetName(), GetFilePath());

        // The bindless DECISION is CPU-only (a text scan of the source plus a
        // plain bool flag — RHI::DescriptorHeap::IsEnabled() — no GL call),
        // so it can be made here; only the raw-GLSL glCreateShader/link that
        // WantsBindlessVariant gates is a GL call, deferred to FinalizeGL().
        // A shader that wants it skips the SPIR-V tiers entirely, same as the
        // old single-phase constructor did.
        m_WantsBindless = WantsBindlessVariant(shaderSources);
        m_WantsGlslRoute = NamesGlslRoute(shaderSources);
        if (m_WantsBindless)
        {
            m_OriginalSourceCode.clear();
            for (const auto& [stage, text] : shaderSources)
            {
                m_OriginalSourceCode[stage] = FString(text);
            }
            return;
        }

        m_VulkanCompileOk = CompileOrGetVulkanBinaries(shaderSources);
        m_OpenGLCompileOk = m_VulkanCompileOk && CompileOrGetOpenGLBinaries();
    }

    // GL half of construction (issue #907): must run on the render thread.
    // Reproduces the exact branch structure the old single-phase constructor
    // had after its CompileOrGet*Binaries() calls, using PrepareCPU()'s
    // results instead of computing them inline.
    void OpenGLShader::FinalizeGL()
    {
        OLO_PROFILE_FUNCTION();

        // The bindless variant is tried FIRST and is allowed to decline. It
        // cannot share the path below — glslang rejects GL_ARB_bindless_texture
        // when generating SPIR-V, so tier 1 would fail on the very shaders this
        // route exists for (issue #691, BindlessShaderPipelineTest).
        // On any failure it falls through to the ordinary path, so a broken
        // bindless branch costs the optimisation and not the shader.
        if (m_WantsBindless && CreateProgramFromRawGLSL(GetOriginalSourceCode()))
        {
            const f64 bindlessTime = m_CompileTimer.ElapsedMillis();
            OLO_CORE_INFO("Shader creation took {0} ms (bindless route)", bindlessTime);
            OLO_SHADER_COMPILATION_END(m_RendererID, m_RendererID != 0, "", bindlessTime);
            return;
        }

        if (m_WantsBindless)
        {
            // Bindless was requested but declined — PrepareCPU() skipped the
            // SPIR-V tiers entirely for this (rare/opt-in) case, so compile
            // them now. This is the one case FinalizeGL() still does real CPU
            // work on the render thread; acceptable because it is the
            // declined case, not the common load-time path this issue speeds up.
            m_VulkanCompileOk = CompileOrGetVulkanBinaries(GetOriginalSourceCode());
            m_OpenGLCompileOk = m_VulkanCompileOk && CompileOrGetOpenGLBinaries();
        }

        if (!m_VulkanCompileOk)
        {
            // A user-authored GLSL syntax/compile error is not an engineering
            // invariant violation — surface it as a Failed shader instead of
            // crashing the editor (issue #568). Already logged via OLO_CORE_CRITICAL.
            m_CompilationStatus = ShaderCompilationStatus::Failed;
        }
        else if (TakesGlslTextRoute() || Utils::AmdDriverTakesGlslTextRoute())
        {
            CreateProgramFromGlslText();
        }
        else if (m_OpenGLCompileOk)
        {
            CreateProgram();
        }
        else
        {
            m_CompilationStatus = ShaderCompilationStatus::Failed;
        }
        const f64 compilationTime = m_CompileTimer.ElapsedMillis();

        // If the shader is still Compiling (async path), report that; otherwise it's Ready/Failed
        if (m_CompilationStatus == ShaderCompilationStatus::Compiling)
        {
            OLO_CORE_INFO("Shader '{}' link issued asynchronously ({:.1f} ms CPU work)", GetName(), compilationTime);
        }
        else
        {
            OLO_CORE_INFO("Shader creation took {0} ms", compilationTime);
        }

        // Register with shader debugger and report compilation
        // For async shaders (still Compiling), defer COMPILATION_END to FinalizeAfterLink
        // where the shader is registered via FinalizeProgram first.
        if (m_CompilationStatus != ShaderCompilationStatus::Compiling)
        {
            OLO_SHADER_COMPILATION_END(m_RendererID, m_RendererID != 0, "", compilationTime);
        }
        else
        {
            m_DeferredCompilationTime = compilationTime;
        }
    }

    TArray<Ref<Shader>> OpenGLShader::PrepareBatch(std::span<const FString> filepaths, std::atomic<u32>* progressCounter)
    {
        OLO_PROFILE_FUNCTION();

        const sizet n = filepaths.size();
        TArray<Ref<Shader>> result;
        result.SetNum(static_cast<i32>(n));

        // Called here too (not a substitute for it): PrepareCPU() below still
        // calls this itself, once per shader, since it must also work for the
        // ordinary single-shader constructor which never goes through this
        // function. Calling it once up front just avoids paying for N
        // existence checks before the first shader that actually needs to
        // create the directory does — it does NOT eliminate the per-shader
        // calls, which stay safe only because CreateCacheDirectoryIfNeeded()
        // uses the non-throwing std::error_code filesystem overloads.
        Utils::CreateCacheDirectoryIfNeeded();

        // CPU tier only (disk read, preprocessing, shaderc, SPIRV-Cross, disk
        // cache, reflection) — no GL call is made until FinalizeBatch() runs,
        // so constructing and preparing each shader on its own worker task is
        // safe. Independent shaders share no mutable state: content-hashed
        // cache filenames, a per-object resource registry, and a mutex-
        // guarded ShaderRegistry/ShaderDebugger for the bookkeeping that IS
        // shared.
        ParallelFor(
            "ShaderPrepareCPU",
            static_cast<i32>(n),
            [&filepaths, &result, progressCounter](const i32 index)
            {
                const auto idx = static_cast<sizet>(index);
                // ParallelFor's worker executor is noexcept (see ParallelFor.h)
                // — an exception escaping here would call std::terminate()
                // instead of the graceful "surface as Failed" behaviour issue
                // #568 established for a broken shader (Reload() catches the
                // equivalent calls for the same reason). shaderc/SPIRV-Cross
                // and filesystem calls can throw, so this must not let one.
                // A caught failure leaves result[idx] null; FinalizeBatch()
                // and ShaderLibrary::FinalizeParallel() already tolerate a
                // null entry (skipped, never added to the library) exactly
                // like any other unrecoverable per-shader failure.
                try
                {
                    auto* raw = new OpenGLShader(PrepareTag{}, filepaths[idx].ToStdString());
                    result[idx] = Ref<Shader>(raw);
                }
                catch (const std::exception& e)
                {
                    OLO_CORE_ERROR("[ShaderPrepareCPU] '{}' threw during CPU-side compile: {}", filepaths[idx].ToView(), e.what());
                }
                catch (...)
                {
                    OLO_CORE_ERROR("[ShaderPrepareCPU] '{}' threw a non-std::exception during CPU-side compile", filepaths[idx].ToView());
                }

                if (progressCounter != nullptr)
                {
                    progressCounter->fetch_add(1, std::memory_order_relaxed);
                }
            });

        return result;
    }

    TArray<Ref<Shader>> OpenGLShader::FinalizeBatch(TArray<Ref<Shader>> prepared, std::span<const bool> alreadyFinal)
    {
        OLO_PROFILE_FUNCTION();

        // GL calls below — the caller contract (Shader::FinalizeBatch) requires
        // this to run on the render thread. Sequential on purpose: each
        // glLinkProgram is issued back-to-back without blocking on it (the
        // driver itself links in the background via
        // GL_ARB/KHR_parallel_shader_compile, polled later by
        // ShaderLibrary::PollPendingShaders) — this loop is just the
        // sequential ISSUING, matching the comment on the original per-shader
        // load loop in Renderer3DLifecycle.cpp.
        const sizet preparedCount = static_cast<sizet>(prepared.Num());
        for (sizet i = 0; i < preparedCount; ++i)
        {
            LaunchProgressChannel::Report({ "Creating graphics programs", i, preparedCount });
            if (i < alreadyFinal.size() && alreadyFinal[i])
            {
                continue; // pack-loaded shader — already fully created upstream
            }

            Ref<Shader>& shaderRef = prepared[i];
            if (!shaderRef)
            {
                continue;
            }

            auto* glShader = static_cast<OpenGLShader*>(shaderRef.get());
            glShader->FinalizeGL();
            if (glShader->IsReady())
            {
                glShader->InitializeResourceRegistry(shaderRef);
            }
        }

        return prepared;
    }

    OpenGLShader::OpenGLShader(std::string name, std::string_view vertexSrc, std::string_view fragmentSrc)
        : m_Name(std::move(name)), m_FilePath(GetName()) // Use name as pseudo-path so shaderc message parser has a valid filename
    {
        OLO_PROFILE_FUNCTION();

        m_CompilationStatus = ShaderCompilationStatus::Pending;

        std::unordered_map<GLenum, std::string> sources;
        sources[GL_VERTEX_SHADER] = vertexSrc;
        sources[GL_FRAGMENT_SHADER] = fragmentSrc;

        OLO_SHADER_COMPILATION_START(GetName(), "runtime_source");

        if (TakesGlslTextRoute() || Utils::AmdDriverTakesGlslTextRoute())
        {
            // The GLSL text route: compile the cross-compiled GLSL directly (no
            // glShaderBinary SPIR-V).
            m_OriginalSourceCode.clear();
            for (const auto& [stage, text] : sources)
            {
                m_OriginalSourceCode[stage] = FString(text);
            }
            if (CompileOrGetVulkanBinaries(sources))
            {
                CreateProgramFromGlslText();
            }
            else
            {
                m_CompilationStatus = ShaderCompilationStatus::Failed;
            }
        }
        else if (CompileOrGetVulkanBinaries(sources) && CompileOrGetOpenGLBinaries())
        {
            CreateProgram();
        }
        else
        {
            m_CompilationStatus = ShaderCompilationStatus::Failed;
        }

        // Source-string shaders (boot/fallback) must be ready immediately —
        // the boot shader is needed to render the warmup progress bar, and
        // the fallback shader is needed for substitution. Force-complete
        // any async link now (safe: we're not inside any ShaderDebugger lock).
        if (m_CompilationStatus == ShaderCompilationStatus::Compiling)
        {
            EnsureLinked();
        }

        OLO_CORE_INFO("Source-string shader '{}' constructor done, status={}, rendererID={}",
                      GetName(), static_cast<int>(m_CompilationStatus), m_RendererID);

        // Register compilation completion
        OLO_SHADER_COMPILATION_END(m_RendererID, m_RendererID != 0, "", 0.0);
    }

    Ref<Shader> OpenGLShader::CreateFromPackData(
        const std::string& name,
        const std::string& filepath,
        std::unordered_map<GLenum, TArray<u32>> vulkanSPIRV,
        std::unordered_map<GLenum, TArray<u32>> openGLSPIRV)
    {
        OLO_PROFILE_FUNCTION();

        auto* raw = new OpenGLShader(PackDataTag{},
                                     name, filepath,
                                     std::move(vulkanSPIRV),
                                     std::move(openGLSPIRV));
        return Ref<Shader>(raw);
    }

    OpenGLShader::OpenGLShader(PackDataTag,
                               const std::string& name,
                               const std::string& filepath,
                               std::unordered_map<GLenum, TArray<u32>> vulkanSPIRV,
                               std::unordered_map<GLenum, TArray<u32>> openGLSPIRV)
        : m_Name(name), m_FilePath(filepath)
    {
        OLO_PROFILE_FUNCTION();

        m_CompilationStatus = ShaderCompilationStatus::Pending;
        m_VulkanSPIRV = std::move(vulkanSPIRV);
        m_OpenGLSPIRV = std::move(openGLSPIRV);

        // Pack-loaded shaders keep their on-disk source path, so they are
        // reloadable by name too (issue #607).
        ShaderRegistry::Get().RegisterShader(GetName(), this);

        // Run reflection on Vulkan SPIR-V (extracts UBO/texture bindings)
        m_ReflectedUniformBlocks.Reset();
        for (auto&& [stage, data] : m_VulkanSPIRV)
        {
            if (!Reflect(stage, data))
            {
                m_CompilationStatus = ShaderCompilationStatus::Failed;
                return;
            }
        }

        // Create GL program from OpenGL SPIR-V (may go async)
        CreateProgram();

        // Force synchronous link — pack-loaded shaders should be instantly usable
        if (m_CompilationStatus == ShaderCompilationStatus::Compiling)
        {
            EnsureLinked();
        }

        OLO_CORE_INFO("[ShaderPack] Created shader '{}' from pack data", GetName());
    }

    OpenGLShader::~OpenGLShader()
    {
        OLO_PROFILE_FUNCTION();

        // Drop the name->shader entry BEFORE this address can be recycled by
        // another allocation — the liveness side-table WeakRef::Lock() consults
        // is keyed by address, so a stale entry could otherwise be locked into a
        // Ref<Shader> pointing at something that is not a shader (issue #607;
        // docs/agent-rules/intrusive-refcount-weakref-races.md).
        if (!m_IsReloadCandidate)
        {
            ShaderRegistry::Get().UnregisterShader(this);
        }

        // Clean up pending shader objects if never finalized
        // These are intermediate compile artifacts, safe to delete immediately
        for (const auto id : m_PendingShaderIDs)
        {
            glDetachShader(m_RendererID, id);
            glDeleteShader(id);
        }
        m_PendingShaderIDs.Reset();

        // Unregister the resource registry from Renderer3D
        // Unregister the resource registry from the shader-system registry map
        if (m_RendererID != 0)
        {
            ShaderResourceRegistry::Unregister(m_RendererID);
        }

        // Shutdown the resource registry
        m_ResourceRegistry.Shutdown();

        // Unregister from shader debugger
        OLO_SHADER_UNREGISTER(m_RendererID);

        // Track GPU memory deallocation — only if FinalizeProgram ran (which tracks the alloc).
        // Async shaders destroyed while still Compiling were never allocated in the tracker.
        if (m_TrackedAllocation)
        {
            OLO_TRACK_DEALLOC(this);
        }

        // m_RendererID == 0 means glCreateProgram() was never called for this
        // object — a CPU-prepared-but-never-finalized shader (issue #908's
        // headless ShaderPack bake: Shader::PrepareBatch() constructs and can
        // destroy these with NO GL context ever having existed in the
        // process, unlike every other caller of this destructor). There is
        // no GL resource to enqueue for deletion, and reaching the block
        // below in that case is actively unsafe rather than merely
        // wasteful: FrameResourceManager::SubmitForDeletion runs its
        // deletion lambda SYNCHRONOUSLY (glDeleteProgram and friends)
        // whenever the manager was never Init()'d, on the assumption that
        // "not yet initialized" always still means "GL context is live,
        // Renderer::Init() just hasn't reached FrameResourceManager yet" —
        // true for every other caller, false for a purely headless process
        // where GLAD's function pointers were never loaded at all, which
        // crashed with an access violation on the unloaded glDeleteProgram.
        if (u32 programId = m_RendererID; programId != 0)
        {
            UnregisterGLProgramLabel(programId);
            FrameResourceManager::Get().SubmitForDeletion([programId]()
                                                          {
                                                          // See Utils::UnbindProgramIfCurrent (issue #625): this
                                                          // program may still be the bound program by the time this
                                                          // deferred deletion runs.
                                                          Utils::UnbindProgramIfCurrent(programId);
                                                          Shader::UnregisterProgram(programId);
                                                          glDeleteProgram(programId); });
        }
    }

    void OpenGLShader::InitializeResourceRegistry(const Ref<Shader>& shaderRef)
    {
        OLO_CORE_TRACE("OpenGLShader: InitializeResourceRegistry called for shader '{0}'", GetName());
        m_ResourceRegistry.SetShader(shaderRef);
        m_ResourceRegistry.Initialize();
        if (m_RendererID != 0)
        {
            ShaderResourceRegistry::Register(m_RendererID, &m_ResourceRegistry);
        }
        OLO_CORE_TRACE("OpenGLShader: Initialized resource registry for shader '{0}'", GetName());
    }

    std::optional<std::string> OpenGLShader::ReadFile(const std::string& filepath)
    {
        OLO_PROFILE_FUNCTION();

        std::ifstream in(filepath, std::ios::binary | std::ios::ate);
        if (!in)
        {
            OLO_CORE_ERROR("Could not open file '{0}'", filepath);
            return std::nullopt;
        }
        const std::streamoff size = in.tellg();
        if (size < 0 || !in.seekg(0))
        {
            OLO_CORE_ERROR("Could not size file '{0}'", filepath);
            return std::nullopt;
        }
        std::string result(static_cast<sizet>(size), '\0');
        if (!in.read(result.data(), size))
        {
            OLO_CORE_ERROR("Could not read file '{0}'", filepath);
            return std::nullopt;
        }
        return result;
    }

    struct OpenGLShader::IncludeContext
    {
        struct Header
        {
            std::optional<std::string> Source;
            sizet GuardedUses = 0;
            bool ExpandedUnconditionally = false;
        };
        std::unordered_map<std::string, Header> Files;
        std::unordered_set<std::string> Active;
        bool Missing = false;
        bool Guarded = false;
        // Bound repeated work in the conditional pass, including small
        // headers with exponential fan-out and large repeated leaves.
        sizet IncludesLeft = 1024;
        sizet BytesLeft = 8 * 1024 * 1024;
    };

    std::string OpenGLShader::ProcessIncludes(const std::string& source, const std::string& directory)
    {
        IncludeContext context;
        auto expanded = ProcessIncludesInternal(source, directory, context);
        if (!context.Missing)
            return expanded;

        // A missing file may be inactive. Replay the cached input with GLSL
        // guards so only active includes consume a header, including any
        // successful siblings nested inside an inactive, incomplete parent.
        context.Guarded = true;
        return ProcessIncludesInternal(source, directory, context);
    }

    namespace
    {
        // Keep line numbers and leave unterminated comments for the compiler.
        // A directive in a block comment must never become a live #error.
        std::string MaskCommentedIncludes(std::string text, bool guarded)
        {
            if (text.find("/*") == std::string::npos)
                return text;
            for (auto pos = text.find('/'); pos != std::string::npos; pos = text.find('/', pos))
            {
                if (text.compare(pos, 2, "//") == 0)
                {
                    pos = std::min(text.find('\n', pos), text.size());
                }
                else if (text.compare(pos, 2, "/*") == 0)
                {
                    const auto end = text.find("*/", pos + 2);
                    if (end == std::string::npos)
                        break;
                    // Replay also needs to recognize directives around comments.
                    // Preserve unrelated comments in ordinary shader cache keys.
                    if (guarded)
                    {
                        for (auto i = pos; i < end + 2; ++i)
                            if (text[i] != '\n')
                                text[i] = ' ';
                        pos = end + 2;
                        continue;
                    }
                    const auto comment = std::string_view(text).substr(pos, end - pos);
                    for (auto offset = comment.find("#include"); offset != std::string_view::npos; offset = comment.find("#include", offset + 1))
                        text[pos + offset] = ' ';
                    pos = end + 2;
                }
                else
                    ++pos;
            }
            return text;
        }

        // Only track nesting. GLSL still evaluates every condition, including
        // driver macros that are unavailable during file preprocessing.
        void TrackConditionalDepth(std::string_view line, sizet& depth)
        {
            const auto hash = line.find_first_not_of(" \t\r\v\f");
            if (hash == std::string_view::npos || line[hash] != '#')
                return;
            const auto start = line.find_first_not_of(" \t\r\v\f", hash + 1);
            if (start == std::string_view::npos)
                return;
            line.remove_prefix(start);
            const auto end = std::ranges::find_if_not(line, ShaderSourceScan::IsIdentifierChar);
            const std::string_view directive(line.begin(), end);
            if (directive == "if" || directive == "ifdef" || directive == "ifndef")
                ++depth;
            else if (directive == "endif" && depth > 0)
                --depth;
        }
    } // namespace

    std::string OpenGLShader::ProcessIncludesInternal(const std::string& source, const std::string& directory, IncludeContext& context, bool conditional)
    {
        OLO_PROFILE_FUNCTION();

        std::stringstream result;
        std::istringstream stream(MaskCommentedIncludes(source, context.Guarded));
        std::string line;
        sizet depth = 0;

        while (std::getline(stream, line))
        {
            if (context.Guarded && !conditional)
                TrackConditionalDepth(line, depth);
            // Check for #include directive
            const std::string includeToken = "#include";
            const auto pos = line.find(includeToken);

            // Skip #include directives that appear inside line comments
            const auto commentPos = line.find("//");
            const bool isCommented = (commentPos != std::string::npos && pos != std::string::npos && commentPos < pos);

            if (pos != std::string::npos && !isCommented)
            {
                // Extract the include file path
                const auto start = line.find_first_of("\"<", pos + includeToken.length());
                const auto end = line.find_first_of("\">", start + 1);

                if (start != std::string::npos && end != std::string::npos)
                {
                    const std::string includePath = line.substr(start + 1, end - start - 1);

                    // Resolve the full path
                    std::filesystem::path fullPath;
                    if (directory.empty())
                    {
                        // Try relative to shader assets directory
                        fullPath = std::filesystem::path("assets/shaders") / includePath;
                    }
                    else
                    {
                        fullPath = std::filesystem::path(directory) / includePath;
                    }

                    const std::string fullPathStr = fullPath.lexically_normal().string();

                    // Read each file once per stage, including failed reads.
                    //
                    // The overwhelmingly common second visit is a DIAMOND, not a
                    // cycle: two headers both including MathCommon.glsl. Reporting it
                    // as "circular include detected" cried wolf 81 times in a single
                    // editor session, on leaf headers that include nothing at all
                    // (GPUScene.glsl 47x, MathCommon.glsl 21x) and so cannot be part
                    // of a cycle by construction. Skipping is correct either way; only
                    // the diagnostic was wrong.
                    auto [it, firstVisit] = context.Files.try_emplace(fullPathStr);
                    if (firstVisit)
                        it->second.Source = ReadFile(fullPathStr);
                    if ((!context.Guarded && !firstVisit) || context.Active.contains(fullPathStr))
                    {
                        OLO_CORE_TRACE("Shader include already present, skipping: {0}", fullPathStr);
                        result << "// Already included: " << includePath << "\n";
                        continue;
                    }

                    // Dropping a missing header can silently select a valid
                    // #else branch. Let GLSL decide whether this directive
                    // is active, just as it does for the header's contents.
                    const auto& includeContent = it->second.Source;
                    if (!includeContent)
                    {
                        context.Missing = true;
                        result << "#error Failed to include: " << includePath << "\n";
                        continue;
                    }
                    const bool inBranch = conditional || depth != 0;
                    if (context.Guarded)
                    {
                        const auto guard = "OLO_INCLUDE_" + Utils::HashHex({ fullPathStr });
                        result << "#ifndef " << guard << "\n#define " << guard << "\n";
                        // Conditional copies may all be inactive. Reserve one
                        // unconditional expansion per file, including its children,
                        // regardless of the budget spent on speculative copies.
                        auto& header = it->second;
                        const bool firstUnconditional = !inBranch && !std::exchange(header.ExpandedUnconditionally, true);
                        if (++header.GuardedUses > 2 && !firstUnconditional)
                        {
                            if (context.IncludesLeft == 0 || includeContent->size() > context.BytesLeft)
                            {
                                result << "#error Shader include expansion limit exceeded\n#endif\n";
                                continue;
                            }
                            --context.IncludesLeft;
                            context.BytesLeft -= includeContent->size();
                        }
                    }
                    context.Active.insert(fullPathStr);
                    result << ProcessIncludesInternal(*includeContent, fullPath.parent_path().string(), context, inBranch) << "\n";
                    context.Active.erase(fullPathStr);
                    if (context.Guarded)
                        result << "#endif\n";
                }
                else
                {
                    OLO_CORE_WARN("Invalid include syntax: {0}", line);
                    result << line << "\n";
                }
            }
            else
            {
                result << line << "\n";
            }
        }

        return result.str();
    }

    // -------------------------------------------------------------------------
    // The heap-bindless compile route (issue #691).
    // -------------------------------------------------------------------------

    bool OpenGLShader::WantsBindlessVariant(const std::unordered_map<GLenum, std::string>& sources)
    {
        // The heap has to be live before the decision, and it is: the backend
        // installs itself in OpenGLRendererAPI::Init, which runs before any
        // shader is compiled. A shader compiled while the toggle was off keeps
        // its slot-based program until it is reloaded — flipping SetEnabled at
        // runtime does not retro-actively rebuild programs, and pretending
        // otherwise would give a half-converted frame.
        if (!RHI::DescriptorHeap::Get().IsEnabled())
        {
            return false;
        }

        // Opt-in is the token itself. A shader that never mentions OLO_BINDLESS
        // has no bindless branch to build, so building one would just compile
        // the same slot-based code down a route with fewer safety nets.
        //
        // OUTSIDE COMMENTS, and that is not pedantry. This decision is
        // program-wide: taking the route makes IsBoundProgramBindless() true, so
        // the seam stops issuing real binds for every input whose declaration is
        // still `layout(binding = N)` (§5c). A shader that merely NAMES the token
        // in prose — "this one is deliberately not OLO_BINDLESS converted" is the
        // obvious way to write that — would silently lose every one of its
        // samplers to black. No shader relies on the comment-inclusive reading
        // today, so this is behaviour-preserving as well as safer. Mirrors
        // RHIBoundaryRatchetTest's rule that a scan must measure code, not prose.
        // THE SECOND TOKEN IS NOT A CONVENIENCE — it exists because the compile
        // ROUTE is observable through the depth buffer, not just through bindings
        // (glsl-shaders §7a-bis). A depth prepass declares `invariant gl_Position` and the colour
        // pass re-tests LEQUAL against the depth it wrote, so the two programs
        // must agree on that position BIT-FOR-BIT. `invariant` cannot deliver
        // that across routes: it constrains one compiler's optimizations, and
        // here the two programs are built by DIFFERENT front-ends — shaderc ->
        // SPIR-V -> SPIRV-Cross -> driver for one, the driver's own GLSL
        // front-end for the other. They round the same expression differently.
        //
        // DepthPrepass.glsl has no samplers, so it would never mention
        // OLO_BINDLESS on its own and would silently stay on the SPIR-V route
        // while its converted colour pass moved to the raw one. Measured on
        // WorldOriginRebaseVisualEvidence: 23340 dropout pixels on the sphere,
        // and NONE on the flat ground — a curved surface's steep depth gradient
        // turns a last-bit disagreement into a visible hole, while a plane hides
        // it. That asymmetry is why this reads as "the sphere is broken" rather
        // than "depth is broken", and it is the whole reason the token is here.
        return std::ranges::any_of(sources,
                                   [](const auto& entry)
                                   {
                                       return Utils::MentionsOutsideComments(entry.second, "OLO_BINDLESS") ||
                                              Utils::MentionsOutsideComments(entry.second,
                                                                             "OLO_BINDLESS_ROUTE_PARITY");
                                   });
    }

    bool OpenGLShader::CreateProgramFromRawGLSL(const std::unordered_map<GLenum, std::string>& sources)
    {
        OLO_PROFILE_FUNCTION();
        m_IsGlslTextRoute = false;

        m_IsBindlessVariant = true;

        // SET HERE, BESIDE m_IsBindlessVariant, AND FOR THE SAME REASON: this
        // function returns early on a linked-program cache hit, so anything
        // derived further down is simply absent on a warm run. The flag would then
        // disagree with the shader actually executing — it reads material offsets
        // while CommandDispatch believes it does not, so the offsets are never
        // written and it samples the reserved null.
        //
        // AND THE MARKER IS AN EXPLICIT OPT-IN, because the obvious ones do not
        // work: `sources` is POST-INCLUDE-RESOLUTION, and include/BindlessHeap.glsl
        // both defines the material accessor macros and names the UBO field inside
        // them. Keying on either token marks every shader that merely INCLUDES the
        // header as a reader, which makes BindPBRTextures skip the material binds
        // engine-wide and renders meshes unlit with no error (issue #691).
        //
        // OUTSIDE COMMENTS, AND WHOLE-IDENTIFIER — the shared scanner, like
        // WantsBindlessVariant above, rather than a raw substring find. This call
        // site was the only one still asking the naive question, and amendment (96)
        // is what turned that from a latent inconsistency into a hazard: a shader
        // on the Vulkan material heap arm explains in PROSE that it deliberately
        // does NOT define this token, naming it to say so. A comment-blind scan
        // reads that sentence as the opt-in. It happens to be harmless today only
        // because those files also define the token for real in their
        // `#elif defined(OLO_BINDLESS)` arm, so the answer is the same by accident;
        // delete the GL arm and the comment alone would keep this true, and
        // BindPBRTextures would withhold the five material binds from a program
        // whose SPIR-V still declares them. ShaderSourceScan.h's own header says
        // the comment skip exists for exactly this, and this site was not using it.
        m_ReadsMaterialHeapOffsets =
            std::ranges::any_of(sources, [](const auto& entry)
                                { return Utils::MentionsOutsideComments(entry.second, "OLO_MATERIAL_HEAP_READER"); });

        // DERIVED HERE, ABOVE THE CACHE-HIT EARLY RETURN, and from `sources`
        // rather than m_OpenGLSourceCode — which is not populated until further
        // down and is therefore EMPTY on a warm run. Deriving it below meant a
        // cache hit left the flag false.
        //
        // `m_IsDeferredCapable` decides whether Renderer3DMeshSubmission routes a
        // mesh into the deferred producer bucket or the forward-overlay fallback,
        // so leaving it false silently misroutes a G-Buffer shader — a whole-frame
        // behaviour change with no error anywhere. That is why this route used to
        // REFUSE such shaders outright.
        //
        // It does not have to. Reflect() sets the flag from SPIRV-Cross's
        // `stage_outputs`, and the same fact is legible in the source we already
        // hold: a fragment `out` declaration whose name starts with `o_GBuffer` or
        // is one of the three sentinels. The prologue/shim patching applied later
        // touches none of those tokens, so the unpatched source answers the same.
        //
        // The OTHER absent piece — `m_ResourceRegistry`'s discovered resources —
        // was checked rather than assumed: `SetResource`, the only thing that
        // consumes them, has ZERO callers in the engine or the editor. Nothing
        // reads that state, so its absence cannot misroute anything.
        //
        // Criteria mirror Reflect()'s exactly; if that list grows, grow this one
        // (ShaderDeferredCapabilityTest pins the two against each other).
        {
            static constexpr std::string_view kGBufferPrefix = "o_GBuffer";
            static constexpr std::array<std::string_view, 3> kGBufferSentinels{ "gAlbedo", "gNormalRoughAO",
                                                                                "gEmissive" };
            for (const auto& [stage, stageSource] : sources)
            {
                if (stage == GL_FRAGMENT_SHADER &&
                    Utils::DeclaresGBufferOutput(stageSource, kGBufferPrefix, kGBufferSentinels))
                {
                    m_IsDeferredCapable = true;
                    OLO_CORE_TRACE("    [Bindless] detected G-Buffer fragment outputs by source scan -> "
                                   "IsDeferredCapable=true");
                    break;
                }
            }
        }

        const GLuint program = glCreateProgram();

        // Hashed from the RAW pre-patch sources, not m_OpenGLSourceCode (the
        // patched text) — this route has no SPIR-V tier to key from, and the
        // patch (prologue + Vulkan-builtin shim) is a pure function of the raw
        // source, so hashing it here and reusing the same value for the save
        // below keeps Load and Save looking at the same key (issue #906).
        // kBindlessPatchVersion covers the patch logic itself, which the raw
        // source can't (see its declaration).
        const std::string contentHash =
            Utils::HashHex({ Utils::kBindlessPatchVersion }) + Utils::HashHexSourceMap(sources);

        // The variant-keyed cache. Same reasoning as the SPIR-V tiers: a linked
        // program binary is the expensive artefact, and it is reusable here even
        // though nothing else about this route is — glGetProgramBinary does not
        // care how the program was built.
        if (LoadProgramBinaryCache(program, contentHash))
        {
            FinalizeProgram(program, {});
            m_CompilationStatus = ShaderCompilationStatus::Ready;
            OLO_CORE_TRACE("[Bindless] Loaded bindless program from binary cache: {}", GetFilePath());
            return true;
        }

        Shader::UnregisterProgram(program);
        glDeleteProgram(program);
        const GLuint freshProgram = glCreateProgram();

        std::vector<GLuint> attached;
        attached.reserve(sources.size());

        // Dump the exact text the driver saw. There are no #line directives on
        // this route (PreProcess splices includes in verbatim), so a reported
        // line number refers to the FLATTENED source and is unusable without it.
        //
        // A LINK failure needs it as much as a compile failure does: NVIDIA
        // reports link-time resource errors against a stage's line too
        // ("Fragment info 0(1515) : error C5041", #1814), and that line pointed
        // at nothing anyone could open until the link branch dumped as well.
        const auto dumpFlattenedStage = [this](GLenum stage, std::string_view flattened)
        {
            const std::filesystem::path dumpPath =
                Utils::GetCacheDirectory() /
                (std::filesystem::path(GetFilePath()).filename().string() +
                 Utils::GLShaderStageCachedOpenGLFileExtension(stage) + ".bindless.failed.glsl");
            if (std::ofstream dump(dumpPath); dump.is_open())
            {
                dump << flattened;
                OLO_CORE_ERROR("  Flattened bindless GLSL dumped to: {}", dumpPath.string());
            }
        };

        bool ok = true;
        // Which step refused the raw GLSL, for the fallback line below.
        std::string failedStep;
        for (const auto& [stage, stageSource] : sources)
        {
            // Inject the define AND the extension directive immediately after
            // `#version`. Both have to be here rather than in
            // include/BindlessHeap.glsl, and the reason is a GLSL rule that bites
            // silently: an `#extension` directive must precede every
            // non-preprocessor token in the unit. A shader that includes the heap
            // header below its first `layout(...)` declaration — which is the
            // natural place to put it, right next to the samplers it replaces —
            // would be ill-formed, and whether that is diagnosed depends on the
            // driver. Injecting here makes include placement a non-issue across
            // every converted shader instead of a per-file rule nobody can see.
            //
            // GL_ARB_shader_draw_parameters is DELIBERATELY NOT ENABLED here — see
            // the shim below. Enabling it changed what `gl_InstanceIndex` resolves
            // to and silently desynchronised every instanced draw.
            //
            // Editing this prologue OR kVulkanBuiltinShims below? Bump
            // Utils::kBindlessPatchVersion — this route's program-binary
            // cache key hashes the raw pre-patch source, which can't see a
            // patch-logic-only change (issue #906).
            //
            // OLO_RAW_BINDLESS_ROUTE (#1814) tells a SHARED include it is being
            // compiled by the driver's own front end, so it can pick the
            // spelling that front end accepts (PBRClosureV2Energy.glsl's
            // `const` tables). It is deliberately NOT the opt-in token: an
            // include that tested `#ifdef OLO_BINDLESS` would name the opt-in
            // in every includer's resolved source and move all of them onto
            // this route, unconverted samplers and all.
            static constexpr std::string_view kPrologue =
                "#extension GL_ARB_bindless_texture : require\n"
                "#define OLO_BINDLESS 1\n"
                "#define OLO_RAW_BINDLESS_ROUTE 1\n";

            std::string patched = stageSource;

            // THE VULKAN-BUILTIN SHIM, and it is the one transform that makes the
            // two variants MORE alike rather than less.
            //
            // The default route is shaderc(vulkan) -> SPIR-V -> SPIRV-Cross -> GLSL,
            // and SPIRV-Cross is what rewrites Vulkan's vertex builtins into their
            // GL spellings. This route bypasses SPIRV-Cross entirely, so without a
            // shim the Vulkan names reach the GL compiler verbatim:
            //
            //     error C7531: global variable gl_InstanceIndex requires
            //                  "#extension GL_KHR_vulkan_glsl : enable" before use
            //
            // and the shader degrades to the slot path with only a
            // `.bindless.failed.glsl` dump to show for it. Renaming in the .glsl is
            // NOT an option: the default path targets Vulkan, where the GL spellings
            // do not exist. The shader genuinely needs both, and something has to
            // bridge them.
            //
            // The replacements are SPIRV-Cross's own, taken from its output for
            // these very shaders rather than derived from the spec:
            //     gl_InstanceIndex -> (gl_InstanceID + gl_BaseInstanceARB)
            //     gl_VertexIndex   -> gl_VertexID
            // (SPIRV-Cross emits the base-instance term behind a
            // `SPIRV_Cross_BaseInstance` macro defined to `gl_BaseInstanceARB`; the
            // expression is inlined here because this route has no macro preamble
            // of its own to hang it on.)
            //
            // Substituting the TEXT rather than `#define`-ing the names is required,
            // not stylistic: GLSL reserves identifiers beginning with `gl_`, so
            // `#define gl_InstanceIndex ...` is ill-formed.
            struct VulkanBuiltinShim
            {
                std::string_view Vulkan;
                std::string_view OpenGL;
            };
            static constexpr std::array<VulkanBuiltinShim, 2> kVulkanBuiltinShims{ {
                // gl_InstanceID ALONE, deliberately — NOT `gl_InstanceID +
                // gl_BaseInstanceARB`, which is what SPIRV-Cross literally prints
                // and what an earlier version of this shim copied.
                //
                // SPIRV-Cross guards that term:
                //     #ifdef GL_ARB_shader_draw_parameters
                //     #define SPIRV_Cross_BaseInstance gl_BaseInstanceARB
                //     #else
                //     uniform int SPIRV_Cross_BaseInstance;   // never set
                //     #endif
                // and the engine's SPIR-V -> GL path does not enable that
                // extension, so every existing draw effectively indexes with
                // `gl_InstanceID + 0`. Enabling the extension here and using the
                // real base instance made this route disagree with the slot path
                // about which instance a vertex belongs to — every vertex stage
                // including InstanceBlock_Vertex.glsl reads its Transform, Normal
                // and PrevTransform from `instances[gl_InstanceIndex]`, so the transforms and normals
                // came from the wrong entry.
                //
                // Measured on WorldOriginRebaseVisualEvidence: 10.097 RMSE with
                // the base-instance term, 5.861 without (the slot path is 1.413;
                // the remainder is the raw-GLSL compile path itself, not this).
                //
                // The rule: match what the engine's OTHER path actually COMPILES
                // TO, not what the translator prints in the abstract.
                { "gl_InstanceIndex", "gl_InstanceID" },
                { "gl_VertexIndex", "gl_VertexID" },
            } };
            for (const auto& [vulkanName, openglName] : kVulkanBuiltinShims)
            {
                // A WHILE LOOP, because the two exits advance by DIFFERENT amounts
                // and a for-increment cannot express that. The old form advanced by
                // openglName.size() in both cases, so a REJECTED match (one that
                // failed the identifier-boundary guard) skipped that many characters
                // and could step over a following genuine occurrence.
                sizet pos = patched.find(vulkanName);
                while (pos != std::string::npos)
                {
                    // Identifier-boundary guard on both ends, so a longer name that
                    // merely CONTAINS one of these is left alone.
                    const sizet after = pos + vulkanName.size();
                    const bool leftOk = (pos == 0) || !Utils::IsIdentifierChar(patched[pos - 1]);
                    const bool rightOk = (after >= patched.size()) || !Utils::IsIdentifierChar(patched[after]);
                    if (leftOk && rightOk)
                    {
                        patched.replace(pos, vulkanName.size(), openglName);
                        pos = patched.find(vulkanName, pos + openglName.size());
                    }
                    else
                    {
                        pos = patched.find(vulkanName, pos + 1u);
                    }
                }
            }
            if (const sizet versionPos = patched.find("#version"); versionPos != std::string::npos)
            {
                const sizet eol = patched.find('\n', versionPos);
                const sizet insertAt = (eol == std::string::npos) ? patched.size() : eol + 1u;
                patched.insert(insertAt, kPrologue);
            }
            else
            {
                patched.insert(0, std::string("#version 460 core\n").append(kPrologue));
            }

            const GLuint shader = glCreateShader(stage);
            const GLchar* const cstr = patched.c_str();
            glShaderSource(shader, 1, &cstr, nullptr);
            const auto compileStart = std::chrono::steady_clock::now();
            glCompileShader(shader);
            ShaderPreparationCounters::Get().AddSourceCompile(
                std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - compileStart).count());

            GLint compiled = GL_FALSE;
            glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
            if (compiled == GL_FALSE)
            {
                GLint length = 0;
                glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
                std::vector<char> log(static_cast<sizet>(length > 0 ? length : 1));
                glGetShaderInfoLog(shader, length, nullptr, log.data());
                OLO_CORE_ERROR("[Bindless] '{}' stage {} failed to compile: {}",
                               GetFilePath(), Utils::GLShaderStageToString(stage), log.data());

                dumpFlattenedStage(stage, patched);

                glDeleteShader(shader);
                failedStep = std::string("the ") + Utils::GLShaderStageToString(stage) + " stage's compile";
                ok = false;
                break;
            }

            glAttachShader(freshProgram, shader);
            attached.push_back(shader);
            m_OpenGLSourceCode[stage] = std::move(patched);
        }

        if (ok)
        {
            glProgramParameteri(freshProgram, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
            const auto linkStart = std::chrono::steady_clock::now();
            glLinkProgram(freshProgram);
            ShaderPreparationCounters::Get().AddProgramLink(
                std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - linkStart).count());

            GLint linked = GL_FALSE;
            glGetProgramiv(freshProgram, GL_LINK_STATUS, &linked);
            if (linked == GL_FALSE)
            {
                GLint length = 0;
                glGetProgramiv(freshProgram, GL_INFO_LOG_LENGTH, &length);
                std::vector<char> log(static_cast<sizet>(length > 0 ? length : 1));
                glGetProgramInfoLog(freshProgram, length, nullptr, log.data());
                OLO_CORE_ERROR("[Bindless] '{}' failed to link: {}", GetFilePath(), log.data());
                for (const auto& [stage, flattened] : m_OpenGLSourceCode)
                    dumpFlattenedStage(stage, std::string_view(flattened));
                failedStep = "the link";
                ok = false;
            }
        }

        for (const GLuint shader : attached)
        {
            glDetachShader(freshProgram, shader);
            glDeleteShader(shader);
        }

        if (!ok)
        {
            Shader::UnregisterProgram(freshProgram);
            glDeleteProgram(freshProgram);
            // Degrade, do not fail. A broken bindless branch must cost the frame
            // its optimisation, never its shader — the caller retries on the
            // ordinary path, which is the one every device without the extension
            // uses anyway.
            //
            // BUT SAY SO, by name and at error level. The driver's message above
            // does not mention the fallback, and the frame still renders, so a
            // program quietly off the route it was asked for was invisible in
            // every bindless run (#1565, #1567).
            OLO_CORE_ERROR("[Bindless] '{}' FELL BACK to the slot-based route: {} rejected its raw GLSL on "
                           "this driver (see the error above). It renders, but does not read the descriptor heap.",
                           GetFilePath(), failedStep);
            m_IsBindlessVariant = false;
            m_ReadsMaterialHeapOffsets = false;
            m_IsDeferredCapable = false;
            m_OpenGLSourceCode.clear();
            return false;
        }

        FinalizeProgram(freshProgram, {});
        SaveProgramBinaryCache(contentHash);
        m_CompilationStatus = ShaderCompilationStatus::Ready;

        // NO SPIR-V MEANS NO Reflect(), so two pieces of state the ordinary route
        // sets would be absent here. This recovers the one that matters.
        //
        OLO_CORE_INFO("[Bindless] '{}' built through the raw-GLSL route (no SPIR-V).", GetName());
        return true;
    }

    std::unordered_map<GLenum, std::string> OpenGLShader::PreProcess(std::string_view source)
    {
        OLO_PROFILE_FUNCTION();

        // Split by #type FIRST, then process includes per stage independently.
        // This avoids false "circular include" warnings when multiple stages
        // include the same file (e.g., CameraMatrices.glsl in both vertex and fragment).
        std::unordered_map<GLenum, std::string> shaderSources;
        const std::string sourceStr(source);

        const char* const typeToken = "#type";
        const sizet typeTokenLength = std::strlen(typeToken);
        sizet pos = sourceStr.find(typeToken, 0);
        while (pos != std::string::npos)
        {
            const sizet eol = sourceStr.find_first_of("\r\n", pos);
            if (eol == std::string::npos)
            {
                OLO_CORE_ERROR("OpenGLShader: incomplete #type directive");
                return {};
            }

            sizet typeStart = pos + typeTokenLength;
            while (typeStart < eol && (sourceStr[typeStart] == ' ' || sourceStr[typeStart] == '\t'))
            {
                ++typeStart;
            }

            sizet typeEnd = typeStart;
            while (typeEnd < eol && sourceStr[typeEnd] != ' ' && sourceStr[typeEnd] != '\t' && sourceStr[typeEnd] != '\r' && sourceStr[typeEnd] != '\n')
            {
                ++typeEnd;
            }

            std::string typeStr = sourceStr.substr(typeStart, typeEnd - typeStart);

            // Vulkan-only stages (VK_EXT_mesh_shader, issue #813): fail the
            // WHOLE load deterministically in every build config — not an
            // assert (a Debug abort for a content-shaped mistake), and not a
            // stage skip (GL links partial programs, so a skipped stage can
            // come back Ready and render garbage). An empty map fails
            // CompileOrGetVulkanBinaries, which is the same IsReady()==false
            // demotion path a compile error takes.
            if (typeStr == "mesh" || typeStr == "task")
            {
                OLO_CORE_ERROR("OpenGLShader: '#type {0}' is a Vulkan-only mesh-shading stage; this shader "
                               "must only be loaded behind RenderCommand::SupportsMeshShaders() — load failed",
                               typeStr);
                shaderSources.clear();
                return shaderSources;
            }

            const GLenum shaderType = Utils::ShaderTypeFromString(typeStr);
            if (shaderType == 0)
            {
                return {};
            }

            const sizet nextLinePos = sourceStr.find_first_not_of("\r\n", eol);
            if (nextLinePos == std::string::npos)
            {
                OLO_CORE_ERROR("OpenGLShader: missing source for '#type {}'", typeStr);
                return {};
            }
            pos = sourceStr.find(typeToken, nextLinePos);

            shaderSources[shaderType] = (pos == std::string::npos) ? sourceStr.substr(nextLinePos) : sourceStr.substr(nextLinePos, pos - nextLinePos);
        }

        // Process includes per stage independently — each stage gets a fresh includedFiles set.
        // Includes are spliced VERBATIM into the stage source (not left as a
        // #include the GPU compiler resolves), so the resulting text already
        // carries every transitively included file's content — the cache key
        // hashed from this text (issue #906) is naturally sensitive to an
        // included header changing, with no separate include-path tracking
        // needed for invalidation.
        for (auto& [type, stageSource] : shaderSources)
        {
            stageSource = ProcessIncludes(stageSource, "");
        }

        return shaderSources;
    }

    // See the declaration (issue #908): reuses the exact two ingredients the
    // per-stage #906 cache key hashes — the preprocessed source per stage
    // (Utils::HashHexSourceMap) and the Vulkan tier's compiler-options
    // descriptor (Utils::VulkanTierOptions::Descriptor) — composed the same
    // way OpenGLShader::CompileOrGetBindlessProgram already does for its own
    // whole-shader program-binary key at line ~1310. A ShaderPack entry and a
    // live compile that hash to the same string are provably the same bytes;
    // anything else is a miss, not a "probably fine".
    std::string OpenGLShader::ComputeContentHash(const std::string& filepath)
    {
        const auto source = ReadFile(filepath);
        if (!source || source->empty())
        {
            return {};
        }

        const auto sources = PreProcess(*source);
        return ComputeContentHashFromSources(sources);
    }

    std::string OpenGLShader::ComputeContentHashFromSources(
        const std::unordered_map<GLenum, std::string>& preprocessedSources)
    {
        if (preprocessedSources.empty())
        {
            return {};
        }

        // Both compiler-option descriptors are folded in, not just the Vulkan
        // tier's: ShaderPack stores BOTH the Vulkan and the OpenGL-cross-
        // compiled SPIR-V under this one hash (ShaderPack::PackShaderInfo),
        // so a hash match is a promise about both. The OpenGL tier's own
        // per-stage cache (CompileOrGetOpenGLBinaries) mixes in
        // OpenGLTierOptions::Descriptor() for exactly this reason — a
        // hand-changed SPIRV-Cross recompile option is otherwise invisible
        // to a pack built before the change, and would keep validating
        // (and serving now-wrong OpenGLSPIRV bytes) forever.
        return Utils::HashHex({ Utils::VulkanTierOptions::Descriptor(), Utils::OpenGLTierOptions::Descriptor() }) +
               Utils::HashHexSourceMap(preprocessedSources);
    }

    namespace
    {
        // ParallelFor workers are noexcept. A shaderc, filesystem or SPIRV-Cross
        // exception must reach the same failure path as a compiler diagnostic,
        // even when Reload's try block is on another thread.
        template<typename Results, typename Compile>
        void CompileShaderStages(const char* label, Results& results, std::atomic<bool>& hasError,
                                 Compile&& compile, EParallelForFlags flags)
        {
            ParallelFor(label, static_cast<i32>(results.size()), [&](i32 index)
                        {
                            try
                            {
                                compile(index);
                                return;
                            }
                            catch (const std::exception& e)
                            {
                                results[index].ErrorMessage = e.what();
                            }
                            catch (...)
                            {
                                results[index].ErrorMessage = "Unknown stage compilation exception";
                            }
                            results[index].Success = false;
                            hasError.store(true, std::memory_order_relaxed); }, flags);
        }
    } // namespace

    bool OpenGLShader::CompileOrGetVulkanBinaries(const std::unordered_map<GLenum, std::string>& shaderSources)
    {
        // No stages is a failed LOAD, never a vacuous success: PreProcess
        // returns an empty map when it rejects the file outright (a Vulkan-only
        // mesh/task stage, issue #813), and an empty program must not link and
        // report Ready.
        if (shaderSources.empty())
        {
            OLO_CORE_ERROR("Shader '{0}' produced no compilable stages — load failed", GetName());
            return false;
        }

        // Store original preprocessed source code for debugging
        m_OriginalSourceCode.clear();
        for (const auto& [stage, text] : shaderSources)
        {
            m_OriginalSourceCode[stage] = FString(text);
        }

        const std::filesystem::path cacheDirectory = Utils::GetCacheDirectory();
        bool disableCache = Utils::IsShaderCacheDisabled();

        auto& shaderData = m_VulkanSPIRV;
        shaderData.clear();

        // Convert map to vector for parallel processing
        std::vector<std::pair<GLenum, std::string>> stageSourcePairs;
        stageSourcePairs.reserve(shaderSources.size());
        for (const auto& [stage, source] : shaderSources)
        {
            stageSourcePairs.emplace_back(stage, source);
        }

        // Thread-safe storage for compilation results
        struct CompilationResult
        {
            GLenum Stage = 0;
            TArray<u32> SpirvData;
            bool Success = false;
            std::string ErrorMessage;
            bool NeedsCache = false;
            std::filesystem::path CachePath;
        };

        std::vector<CompilationResult> results(stageSourcePairs.size());
        std::atomic<bool> hasError{ false };

        // Parallel compile all shader stages using Task System
        // shaderc::Compiler is thread-safe and can be used from multiple threads
        CompileShaderStages(
            "ShaderCompileVulkan", results, hasError,
            [this, &hasError, &stageSourcePairs, &results, &cacheDirectory, &disableCache](i32 index)
            {
                // Record the stage before the early-out below so the collect loop can
                // still identify (and log) this result even if this task never runs —
                // the default-constructed CompilationResult::Stage is 0, which isn't a
                // valid GLenum and would otherwise hit GLShaderStageToString's own
                // switch-default assert when logging the failure.
                const auto& [stage, source] = stageSourcePairs[index];
                CompilationResult& result = results[index];
                result.Stage = stage;

                if (hasError.load(std::memory_order_relaxed))
                    return; // Early exit if another stage failed

                // Content-addressed key (issue #906): the preprocessed SOURCE
                // (includes already resolved by PreProcess) plus every option
                // that affects the compiled bytes, plus the stage — two inputs
                // that hash the same ARE the same, so a hit needs no staleness
                // check, and a fresh worktree with byte-identical shaders
                // lands on the exact same filename a warm cache already has.
                const std::filesystem::path shaderFilePath = GetFilePath();
                const std::string contentHash = Utils::HashHex({ source, Utils::VulkanTierOptions::Descriptor(),
                                                                 Utils::GLShaderStageToString(stage) });
                const std::filesystem::path cachedPath =
                    cacheDirectory / (shaderFilePath.filename().string() + "." + contentHash +
                                      Utils::GLShaderStageCachedVulkanFileExtension(stage));
                result.CachePath = cachedPath;

                // Try to load from cache first — existence alone is validity,
                // the hash already proves the content and options match. A
                // malformed file (truncated by a concurrent/interrupted write
                // to the shared cache) is a cache miss, not a crash.
                if (auto in = ShaderCachePaths::OpenStage(cachedPath, std::ios::in | std::ios::binary);
                    in.is_open() && !disableCache && Utils::TryReadSpirvCacheFile(in, result.SpirvData))
                {
                    result.Success = true;
                    result.NeedsCache = false;
                    return;
                }

                // Log before compilation so crashes leave a breadcrumb
                OLO_CORE_TRACE("[Vulkan SPIR-V] Compiling '{}' stage {}",
                               GetFilePath(), Utils::GLShaderStageToString(stage));

                // Compile the shader - each thread creates its own compiler and options
                // (shaderc is thread-safe but options are not shared)
                shaderc::Compiler compiler;
                shaderc::CompileOptions options;
                Utils::VulkanTierOptions::Apply(options);

                const auto compileStart = std::chrono::steady_clock::now();
                shaderc::SpvCompilationResult spirvModule = compiler.CompileGlslToSpv(
                    source, Utils::GLShaderStageToShaderC(stage), GetFilePath().c_str(), options);
                ShaderPreparationCounters::Get().AddSourceCompile(
                    std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - compileStart).count());

                if (spirvModule.GetCompilationStatus() != shaderc_compilation_status_success)
                {
                    result.Success = false;
                    result.ErrorMessage = spirvModule.GetErrorMessage();
                    OLO_CORE_ERROR("[Vulkan SPIR-V] Compilation FAILED for '{}' stage {}: {}",
                                   GetFilePath(), Utils::GLShaderStageToString(stage), result.ErrorMessage);
                    hasError.store(true, std::memory_order_relaxed);
                    return;
                }

                result.SpirvData = TArray<u32>(spirvModule.cbegin(), static_cast<i32>(spirvModule.cend() - spirvModule.cbegin()));
                result.Success = true;
                result.NeedsCache = !disableCache;
            },
            // See m_SkipNestedParallelism: this shader's own stages don't need
            // a second, nested layer of parallelism when PrepareBatch()'s
            // outer ParallelFor across shaders already provides it.
            m_SkipNestedParallelism ? EParallelForFlags::ForceSingleThread : EParallelForFlags::None);

        // Collect results and write cache (sequential to avoid map race conditions).
        // This loop itself is single-threaded (ParallelFor above already joined all
        // workers), so accumulating into a plain local bool is race-free — the
        // subtlety is only that a later *successful* stage must not make the overall
        // result look like a success after an earlier stage failed.
        bool anyStageFailed = false;
        for (const auto& result : results)
        {
            if (!result.Success)
            {
                // A stage that never ran because an earlier stage already tripped
                // |hasError| carries an empty ErrorMessage — still a real failure.
                OLO_CORE_CRITICAL("[OpenGL] SPIR-V compilation failed for '{}' (stage {}): {}",
                                  GetFilePath(), Utils::GLShaderStageToString(result.Stage), result.ErrorMessage);
                anyStageFailed = true;
                continue;
            }

            shaderData[result.Stage] = result.SpirvData;

            // Write to cache if needed. Atomic (temp file + rename) — see
            // Utils::WriteSpirvCacheFileAtomic: two shaders in this same
            // cross-shader ParallelFor batch can hash to the same cache
            // path, so a plain std::ofstream here is a torn-file race that
            // did not exist before this PR.
            if (result.NeedsCache)
            {
                Utils::WriteSpirvCacheFileAtomic(result.CachePath, result.SpirvData);
            }
        }

        if (anyStageFailed)
            return false;

        m_ReflectedUniformBlocks.Reset();
        for (auto&& [stage, data] : shaderData)
        {
            if (!Reflect(stage, data))
                return false;
        }

        return true;
    }

    bool OpenGLShader::CompileOrGetOpenGLBinaries()
    {
        auto& shaderData = m_OpenGLSPIRV;

        const std::filesystem::path cacheDirectory = Utils::GetCacheDirectory();
        bool disableCache = Utils::IsShaderCacheDisabled();

        shaderData.clear();
        m_OpenGLSourceCode.clear();

        // Convert map to vector for parallel processing
        std::vector<std::pair<GLenum, TArray<u32>>> stageSpirvPairs;
        stageSpirvPairs.reserve(m_VulkanSPIRV.size());
        for (const auto& [stage, spirv] : m_VulkanSPIRV)
        {
            stageSpirvPairs.emplace_back(stage, spirv);
        }

        // Thread-safe storage for compilation results
        struct OpenGLCompilationResult
        {
            GLenum Stage = 0;
            TArray<u32> SpirvData;
            std::string GlslSource;
            bool Success = false;
            std::string ErrorMessage;
            bool NeedsCache = false;
            std::filesystem::path CachePath;
        };

        std::vector<OpenGLCompilationResult> results(stageSpirvPairs.size());
        std::atomic<bool> hasError{ false };

        // Parallel compile/cross-compile all shader stages using Task System
        CompileShaderStages(
            "ShaderCompileOpenGL", results, hasError,
            [this, &hasError, &stageSpirvPairs, &results, &cacheDirectory, &disableCache](i32 index)
            {
                // Record the stage before the early-out below — see the matching
                // comment in CompileOrGetVulkanBinaries's ParallelFor lambda.
                const auto& [stage, vulkanSpirv] = stageSpirvPairs[index];
                OpenGLCompilationResult& result = results[index];
                result.Stage = stage;

                if (hasError.load(std::memory_order_relaxed))
                    return;

                // Content-addressed key (issue #906): the input is the Vulkan
                // tier's OUTPUT SPIR-V (itself already content-addressed), so
                // hashing it here transitively covers the original source and
                // its options — if tier 1 misses and recompiles, this tier's
                // key changes too and correctly misses in lockstep.
                const std::filesystem::path shaderFilePath = GetFilePath();
                const std::string contentHash = Utils::HashHexBytes(
                    vulkanSpirv, { Utils::OpenGLTierOptions::Descriptor(), Utils::GLShaderStageToString(stage) });
                const std::filesystem::path cachedPath =
                    cacheDirectory / (shaderFilePath.filename().string() + "." + contentHash +
                                      Utils::GLShaderStageCachedOpenGLFileExtension(stage));
                result.CachePath = cachedPath;

                // Try to load from cache first — existence alone is validity.
                // A malformed file is a cache miss, not a crash — see
                // TryReadSpirvCacheFile.
                if (auto in = ShaderCachePaths::OpenStage(cachedPath, std::ios::in | std::ios::binary);
                    in.is_open() && !disableCache && Utils::TryReadSpirvCacheFile(in, result.SpirvData))
                {
                    result.Success = true;
                    result.NeedsCache = false;
                    return;
                }

                // Cross-compile Vulkan SPIR-V to GLSL using spirv-cross
                spirv_cross::CompilerGLSL glslCompiler(vulkanSpirv.GetData(), static_cast<sizet>(vulkanSpirv.Num()));

                spirv_cross::CompilerGLSL::Options glslOptions;
                glslOptions.version = 450;
                glslOptions.es = false;
                glslOptions.vulkan_semantics = false;
                glslOptions.separate_shader_objects = false;
                glslOptions.enable_420pack_extension = true;
                glslOptions.emit_uniform_buffer_as_plain_uniforms = false;
                glslCompiler.set_common_options(glslOptions);

                glslCompiler.require_extension("GL_ARB_separate_shader_objects");

                // Preserve resource names
                auto resources = glslCompiler.get_shader_resources();
                auto preserveResourceNames = [&glslCompiler](const auto& resourceList)
                {
                    for (const auto& resource : resourceList)
                    {
                        std::string originalName = resource.name;
                        if (!originalName.empty() && originalName.find("_") != 0)
                        {
                            glslCompiler.set_name(resource.id, originalName);
                        }
                    }
                };

                preserveResourceNames(resources.uniform_buffers);
                preserveResourceNames(resources.stage_inputs);
                preserveResourceNames(resources.stage_outputs);
                preserveResourceNames(resources.storage_buffers);

                result.GlslSource = glslCompiler.compile();

                // Log before compilation so crashes leave a breadcrumb
                OLO_CORE_TRACE("[OpenGL SPIR-V] Compiling '{}' stage {} ({} lines of cross-compiled GLSL)",
                               GetFilePath(), Utils::GLShaderStageToString(stage),
                               std::ranges::count(result.GlslSource, '\n'));

                // Compile GLSL to OpenGL SPIR-V
                shaderc::Compiler compiler;
                shaderc::CompileOptions options;
                options.SetTargetEnvironment(shaderc_target_env_opengl, shaderc_env_version_opengl_4_5);
                options.SetPreserveBindings(true);
                // Suppress warnings: cross-compiled GLSL from spirv-cross can
                // trigger glslang warnings whose format crashes shaderc's
                // message parser (assertion in message.cc).
                options.SetSuppressWarnings();

                const auto compileStart = std::chrono::steady_clock::now();
                shaderc::SpvCompilationResult spirvModule = compiler.CompileGlslToSpv(
                    result.GlslSource, Utils::GLShaderStageToShaderC(stage), GetFilePath().c_str(), options);
                ShaderPreparationCounters::Get().AddSourceCompile(
                    std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - compileStart).count());

                if (spirvModule.GetCompilationStatus() != shaderc_compilation_status_success)
                {
                    result.Success = false;
                    result.ErrorMessage = spirvModule.GetErrorMessage();
                    OLO_CORE_ERROR("[OpenGL SPIR-V] Cross-compilation FAILED for '{}' stage {}: {}",
                                   GetFilePath(), Utils::GLShaderStageToString(stage), result.ErrorMessage);

                    // Dump the generated GLSL to a temp file for post-mortem debugging
                    auto const dumpPath = cacheDirectory / (shaderFilePath.filename().string() + Utils::GLShaderStageCachedOpenGLFileExtension(stage) + ".failed.glsl");
                    if (std::ofstream dump(dumpPath); dump.is_open())
                    {
                        dump << result.GlslSource;
                        OLO_CORE_ERROR("  Cross-compiled GLSL source dumped to: {}", dumpPath.string());
                    }

                    hasError.store(true, std::memory_order_relaxed);
                    return;
                }

                result.SpirvData = TArray<u32>(spirvModule.cbegin(), static_cast<i32>(spirvModule.cend() - spirvModule.cbegin()));
                result.Success = true;
                result.NeedsCache = !disableCache;
            },
            // See m_SkipNestedParallelism (same rationale as CompileOrGetVulkanBinaries's ParallelFor call above).
            m_SkipNestedParallelism ? EParallelForFlags::ForceSingleThread : EParallelForFlags::None);

        // Collect results and write cache (sequential). Single-threaded here too
        // (ParallelFor above already joined), so this bool accumulation is race-free.
        bool anyStageFailed = false;
        for (const auto& result : results)
        {
            if (!result.Success)
            {
                OLO_CORE_CRITICAL("[OpenGL] SPIR-V cross-compilation failed for '{}' (stage {}): {}",
                                  GetFilePath(), Utils::GLShaderStageToString(result.Stage), result.ErrorMessage);
                anyStageFailed = true;
                continue;
            }

            shaderData[result.Stage] = result.SpirvData;
            if (!result.GlslSource.empty())
            {
                m_OpenGLSourceCode[result.Stage] = result.GlslSource;
            }

            // Write to cache if needed. Atomic (temp file + rename) — see
            // Utils::WriteSpirvCacheFileAtomic: two shaders in this same
            // cross-shader ParallelFor batch can hash to the same cache
            // path, so a plain std::ofstream here is a torn-file race that
            // did not exist before this PR.
            if (result.NeedsCache)
            {
                Utils::WriteSpirvCacheFileAtomic(result.CachePath, result.SpirvData);
            }
        }

        return !anyStageFailed;
    }

    void OpenGLShader::FinalizeProgram(GLenum const& program, [[maybe_unused]] const std::unordered_map<GLenum, TArray<u32>>& spirvMap)
    {
        OLO_CORE_TRACE("FinalizeProgram: '{}' program={}, spirvMap stages={}", GetName(), program, spirvMap.size());
        m_RendererID = program;
        if (!m_IsReloadCandidate)
        {
            PublishProgram();
        }

        // Record the variant against the NATIVE id so a bind that never reaches
        // Bind() — CommandDispatch binds by handle through
        // RendererAPI::BindShaderProgram — can still publish it. Registered
        // unconditionally (true AND false) because GL reissues freed program
        // names: a slot-based program inheriting a retired bindless id would
        // otherwise be told it reads the heap (issue #691).
        Shader::RegisterProgramBindless(m_RendererID, m_IsBindlessVariant);

        // AND THE MATERIAL-OFFSET FLAG, for the same reason and in the same place.
        // It used to be registered at the very end of CreateProgramFromRawGLSL,
        // which the binary-cache hit returns before reaching — so a warm run built
        // a bindless program that never announced it reads per-material offsets,
        // and BindPBRTextures went on issuing the five material binds that program
        // had already withdrawn. Gated on m_IsBindlessVariant so a slot-based
        // program inheriting a retired bindless program id cannot be told it reads
        // the heap (issue #691).
        Shader::RegisterProgramMaterialOffsets(m_RendererID, m_IsBindlessVariant && m_ReadsMaterialHeapOffsets);

        // What this program's uniform blocks are called, for the binding
        // contract. Unconditionally, like the two above: GL reissues program
        // names, and a program must not inherit the names of the program that
        // had its id before.
        //
        // The raw route compiles no SPIR-V. Leave block naming to the driver.
        const std::span<const OpenGLBlockContract::DeclaredBlock> reflectedBlocks(
            m_ReflectedUniformBlocks.GetData(), static_cast<sizet>(m_ReflectedUniformBlocks.Num()));
        OpenGLBlockContract::DeclareProgramBlocks(
            m_RendererID, m_IsBindlessVariant ? std::span<const OpenGLBlockContract::DeclaredBlock>{} : reflectedBlocks);

        // Name the program for GPU debuggers (RenderDoc/NSight) and register it
        // in the CPU-side label registry so the GL debug callback can resolve
        // driver perf messages that reference a raw program id (e.g. NVIDIA
        // id 131218 shader-recompile warnings) to this shader's name.
        if (!GetName().empty())
        {
            glObjectLabel(GL_PROGRAM, program, -1, GetName().c_str());
            RegisterGLProgramLabel(program, GetName());
        }

#ifdef OLO_DEBUG
        // OLO_SHADER_SET_SOURCE is empty in production. SPIRV-Cross still
        // decompiled every stage, even on a program binary hit.
        OLO_CORE_TRACE("FinalizeProgram: '{}' decompiling SPIR-V for debugger...", GetName());
        // Store shader source code in debugger
        for (const auto& [stage, spirv] : spirvMap)
        {
            OLO_CORE_TRACE("FinalizeProgram: '{}' decompiling stage {} ({} words)...",
                           GetName(), Utils::GLShaderStageToString(stage), spirv.Num());
            spirv_cross::CompilerGLSL glslCompiler(spirv.GetData(), static_cast<sizet>(spirv.Num()));
            const std::string generatedGLSL = glslCompiler.compile();

            std::string originalSource;
            if (auto originalIt = m_OriginalSourceCode.find(stage); originalIt != m_OriginalSourceCode.end())
            {
                originalSource = originalIt->second.ToStdString();
            }

            const std::span<const u8> spirvBytes{ reinterpret_cast<const u8*>(spirv.GetData()),
                                                  static_cast<sizet>(spirv.Num()) * sizeof(u32) };

            OLO_SHADER_SET_SOURCE(m_RendererID, GLStageToShaderStage(stage),
                                  originalSource, generatedGLSL, spirvBytes);
        }
        OLO_CORE_TRACE("FinalizeProgram: '{}' complete", GetName());
#endif
    }

    void OpenGLShader::CreateProgram()
    {
        m_IsGlslTextRoute = false;
        GLuint program = glCreateProgram();

        // Reuse the key for a synchronous link while it is still in scope.
        const std::string contentHash = Utils::HashHexSpirvMap(m_OpenGLSPIRV);

        // Try to load from the program-binary cache first. The shared helper parses
        // the on-disk framing, calls glProgramBinary, and soft-checks GL_LINK_STATUS;
        // on any miss/failure it returns false and we fall through to a full compile.
        if (LoadProgramBinaryCache(program, contentHash))
        {
            FinalizeProgram(program, m_OpenGLSPIRV);
            m_CompilationStatus = ShaderCompilationStatus::Ready;
            OLO_CORE_TRACE("Loaded shader program from binary cache: {0}", GetFilePath());
            return;
        }

        // Cache miss or invalid binary: discard the (possibly dirtied) program object
        // and recreate a clean one for compilation from SPIR-V.
        Shader::UnregisterProgram(program);
        glDeleteProgram(program);
        program = glCreateProgram();

        // Compile from SPIR-V if cache miss or invalid
        TArray<GLuint> shaderIDs;
        for (auto&& [stage, spirv] : m_OpenGLSPIRV)
        {
            const GLuint shaderID = shaderIDs.Emplace_GetRef(glCreateShader(stage));
            glShaderBinary(1, &shaderID, GL_SHADER_BINARY_FORMAT_SPIR_V, spirv.GetData(), static_cast<GLsizei>(spirv.Num() * sizeof(u32)));
            glSpecializeShader(shaderID, "main", 0, nullptr, nullptr);
            glAttachShader(program, shaderID);
        }

        // Tell the driver we may retrieve the program binary later (required by spec
        // for glGetProgramBinary; without this, Mesa/radeonsi can crash in SaveProgramBinaryCache).
        glProgramParameteri(program, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
        const auto linkStart = std::chrono::steady_clock::now();
        glLinkProgram(program);
        // Issue time only: under parallel shader compile the link finishes later
        // (PollCompilationStatus), and a use that cannot wait for it is counted
        // in ForceLinkAtUse as a forced link (#1345).
        ShaderPreparationCounters::Get().AddProgramLink(
            std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - linkStart).count());

        // Both paths own the same pending objects until GL_LINK_STATUS is
        // known. Only the parallel path defers that query to a poll or use.
        m_RendererID = program;
        m_PendingShaderIDs = std::move(shaderIDs);
        if (OpenGLContext::HasParallelShaderCompile())
        {
            m_CompilationStatus = ShaderCompilationStatus::Compiling;
            return;
        }
        FinalizeAfterLink(contentHash);
    }

    // ========================================================================
    // Async link helpers
    // ========================================================================

    // A driver update invalidates every previously saved GL program binary at
    // once — see SyncProgramBinaryCacheDriverStamp (OpenGLProgramBinaryCache.h)
    // for the full rationale; the wipe/stamp logic lives there, GL-free, so it
    // is unit-tested (ShaderBinaryCacheRoundTripTest). This wrapper only builds
    // the driver identity string, which needs a current GL context (both call
    // sites are shader compile/link paths, which guarantee that).
    static bool EnsureProgramBinaryCacheMatchesDriver()
    {
        static std::once_flag s_Once;
        static bool s_PackageMatches = false;
        std::call_once(s_Once, []()
                       {
            const auto* vendor = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
            const auto* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
            const auto* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
            const std::string stamp = std::string(vendor ? vendor : "?") + "|" +
                                      (renderer ? renderer : "?") + "|" +
                                      (version ? version : "?");

            std::ifstream packaged(ShaderCachePaths::PackagedPath(Utils::GetCacheDirectory() / kProgramBinaryDriverStampFileName));
            std::string bakedStamp;
            s_PackageMatches = std::getline(packaged, bakedStamp) && bakedStamp == stamp;
            const DriverStampSyncResult sync =
                SyncProgramBinaryCacheDriverStamp(Utils::GetCacheDirectory(), stamp);

            // First run ever (no stamp, no binaries) is not worth a log line.
            if (sync.Mismatched && (!sync.PreviousStamp.empty() || sync.RemovedBinaries > 0))
            {
                OLO_CORE_INFO("Program-binary cache invalidated by driver change ({0} stale binaries dropped; '{1}' -> '{2}'). "
                              "Shaders recompile once this launch and re-cache.",
                              sync.RemovedBinaries,
                              sync.PreviousStamp.empty() ? "<no stamp>" : sync.PreviousStamp, stamp);
            } });
        return s_PackageMatches;
    }

    bool OpenGLShader::LoadProgramBinaryCache(GLenum program, const std::string& contentHash) const
    {
        OLO_PROFILE_FUNCTION();

        if (Utils::IsShaderCacheDisabled())
            return false;

        const bool packageMatches = EnsureProgramBinaryCacheMatchesDriver();

        const std::filesystem::path cacheDirectory = Utils::GetCacheDirectory();
        const std::filesystem::path shaderFilePath = GetFilePath();
        const std::filesystem::path cachedPath =
            cacheDirectory / (shaderFilePath.filename().string() + "." + contentHash + ProgramBinaryCacheSuffix());

        std::ifstream in(cachedPath, std::ios::binary);
        if (!in.is_open() && packageMatches)
            in.open(ShaderCachePaths::PackagedPath(cachedPath), std::ios::binary);
        if (!in.is_open())
            return false;

        const std::optional<ProgramBinary> binary = ReadProgramBinary(in);
        in.close();
        if (!binary)
        {
            OLO_CORE_WARN("Shader program binary cache corrupt or truncated, recompiling: {0}", cachedPath.string());
            return false;
        }

        glProgramBinary(program, binary->Format, binary->Data.data(), static_cast<GLsizei>(binary->Data.size()));

        // Soft link-status check: loading a cached binary is a best-effort optimisation, so
        // a failure here must fall back to recompilation rather than abort. (The old AMD path
        // used the fatal VerifyProgramLink() here, which OLO_DEBUGBREAK()s on every launch.)
        // A failure here is legal per the GL spec — the driver may reject a binary whose
        // source has changed or that was produced by a different driver version — so we log
        // the program info log to disambiguate that expected case from a genuine framing bug.
        GLint isLinked = GL_FALSE;
        glGetProgramiv(program, GL_LINK_STATUS, &isLinked);
        if (isLinked != GL_TRUE)
        {
            ShaderPreparationCounters::Get().AddProgramBinaryReject();
            GLint logLength = 0;
            glGetProgramiv(program, GL_INFO_LOG_LENGTH, &logLength);
            std::string infoLog;
            if (logLength > 0)
            {
                infoLog.resize(static_cast<sizet>(logLength));
                glGetProgramInfoLog(program, logLength, nullptr, infoLog.data());
            }
            // A rejected binary is a LEGAL cache miss, not an engine bug: the
            // GL spec allows the driver to reject a stored binary at any time,
            // and NVIDIA does so for inputs beyond the driver build we stamp
            // against (observed: some — not all — first launches after an
            // engine rebuild reject every startup binary with "not compatible
            // with current driver/hardware combination", then the very next
            // launch loads the rewritten set cleanly). The recompile-and-resave
            // below self-heals it, so one launch-level WARN carries all the
            // signal; per-shader WARNs turned an expected miss into a ~105-line
            // flood. Individual rejections stay visible at trace.
            static std::atomic<bool> s_RejectionWarned{ false };
            if (!s_RejectionWarned.exchange(true))
            {
                OLO_CORE_WARN("Cached program binary rejected by the driver, recompiling from SPIR-V: {0}{1}. "
                              "This is an expected cache miss (drivers may reject stored binaries after driver, "
                              "hardware, or application changes; the cache rewrites itself this launch). "
                              "Further rejections this session log at trace.",
                              shaderFilePath.string(), infoLog.empty() ? std::string{} : " (" + infoLog + ")");
            }
            else
            {
                OLO_CORE_TRACE("Cached program binary rejected, recompiling: {0}", shaderFilePath.string());
            }
            return false;
        }

        // Counted here, beside the reject, so every route that restores a
        // binary (SPIR-V, bindless, the AMD GLSL route) reports the hit (#1345).
        ShaderPreparationCounters::Get().AddProgramBinaryHit();
        return true;
    }

    void OpenGLShader::SaveProgramBinaryCache(const std::string& contentHash) const
    {
        OLO_PROFILE_FUNCTION();

        if (Utils::IsShaderCacheDisabled() || m_RendererID == 0)
            return;

        EnsureProgramBinaryCacheMatchesDriver();

        // Mesa radeonsi crashes in glGetProgramiv(GL_PROGRAM_BINARY_LENGTH) for
        // programs compiled from SPIR-V binary (glShaderBinary + glSpecializeShader).
        // The GLSL text route (CreateProgramFromGlslText) has its own cache save that
        // works correctly (it compiles from cross-compiled GLSL text instead).
        if (Utils::IsAmdGpu() && !m_OpenGLSPIRV.empty())
            return;

        GLint formats = 0;
        glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &formats);
        if (formats <= 0)
            return;

        Utils::CreateCacheDirectoryIfNeeded();
        GLint length = 0;
        glGetProgramiv(m_RendererID, GL_PROGRAM_BINARY_LENGTH, &length);
        if (length <= 0)
            return;

        auto shaderData = std::vector<char>(length);
        u32 format = 0;
        glGetProgramBinary(m_RendererID, length, nullptr, &format, shaderData.data());

        const std::filesystem::path cacheDirectory = Utils::GetCacheDirectory();
        const std::filesystem::path shaderFilePath = GetFilePath();
        const std::filesystem::path cachedPath =
            cacheDirectory / (shaderFilePath.filename().string() + "." + contentHash + ProgramBinaryCacheSuffix());

        std::ofstream out(cachedPath, std::ios::out | std::ios::binary);
        if (out.is_open())
        {
            WriteProgramBinary(out, format, shaderData.data(), shaderData.size());
            out.flush();
            out.close();
            OLO_CORE_TRACE("Saved shader program binary to cache: {0}", cachedPath.string());
        }
    }

    void OpenGLShader::FinalizeAfterLink(const std::string& contentHash)
    {
        OLO_PROFILE_FUNCTION();

        const bool deferred = m_CompilationStatus == ShaderCompilationStatus::Compiling;
        OLO_CORE_TRACE("FinalizeAfterLink: Checking link status for '{}' (ID {})", GetName(), m_RendererID);
        // Check link status (driver should be done by now)
        GLint isLinked = 0;
        glGetProgramiv(m_RendererID, GL_LINK_STATUS, &isLinked);
        OLO_CORE_TRACE("FinalizeAfterLink: '{}' link status = {}", GetName(), isLinked);

        // Clean up individual shader objects regardless of success
        for (const auto id : m_PendingShaderIDs)
        {
            glDetachShader(m_RendererID, id);
            glDeleteShader(id);
        }
        m_PendingShaderIDs.Reset();

        if (GL_FALSE == isLinked)
        {
            GLint maxLength = 0;
            glGetProgramiv(m_RendererID, GL_INFO_LOG_LENGTH, &maxLength);

            std::string infoLog;
            if (maxLength > 0)
            {
                infoLog.resize(static_cast<sizet>(maxLength));
                glGetProgramInfoLog(m_RendererID, maxLength, nullptr, infoLog.data());
            }
            OLO_CORE_CRITICAL("[OpenGL] Shader linking failed for '{}':\n{}", GetFilePath(), infoLog.c_str());

            Shader::UnregisterProgram(m_RendererID);
            glDeleteProgram(m_RendererID);
            m_RendererID = 0;
            m_CompilationStatus = ShaderCompilationStatus::Failed;
            if (deferred)
            {
                OLO_SHADER_COMPILATION_END(0, false, infoLog.c_str(), m_DeferredCompilationTime);
            }
            m_DeferredCompilationTime = 0.0;
            return;
        }

        OLO_CORE_TRACE("FinalizeAfterLink: Calling FinalizeProgram for '{}'...", GetName());
        FinalizeProgram(m_RendererID, m_OpenGLSPIRV);
        OLO_CORE_TRACE("FinalizeAfterLink: Saving cache for '{}'...", GetName());
        // This route always builds from m_OpenGLSPIRV (the ordinary,
        // non-bindless, non-AMD-workaround path) — see SaveProgramBinaryCache's
        // header comment for why the other two routes hash something else.
        SaveProgramBinaryCache(deferred ? Utils::HashHexSpirvMap(m_OpenGLSPIRV) : contentHash);
        m_CompilationStatus = ShaderCompilationStatus::Ready;

        // Now that the shader is registered via FinalizeProgram, report deferred compilation end
        if (deferred)
        {
            OLO_SHADER_COMPILATION_END(m_RendererID, true, "", m_DeferredCompilationTime);
        }
        m_DeferredCompilationTime = 0.0;

        OLO_CORE_TRACE("FinalizeAfterLink: Shader '{}' is Ready", GetName());
    }

    bool OpenGLShader::PollCompilationStatus()
    {
        OLO_PROFILE_FUNCTION();

        if (m_CompilationStatus != ShaderCompilationStatus::Compiling)
            return m_CompilationStatus == ShaderCompilationStatus::Ready || m_CompilationStatus == ShaderCompilationStatus::Failed;

        // Poll the driver — GL_COMPLETION_STATUS_ARB is non-blocking
        GLint complete = GL_FALSE;
        glGetProgramiv(m_RendererID, GL_COMPLETION_STATUS_ARB, &complete);

        if (complete == GL_TRUE)
        {
            FinalizeAfterLink();
            return true;
        }

        return false; // Still compiling
    }

    void OpenGLShader::EnsureLinked()
    {
        OLO_PROFILE_FUNCTION();

        if (m_CompilationStatus == ShaderCompilationStatus::Failed)
        {
            glUseProgram(0);
            return;
        }

        if (m_CompilationStatus != ShaderCompilationStatus::Compiling)
            return;

        OLO_CORE_INFO("EnsureLinked: Force-completing shader '{}' (ID {})", GetName(), m_RendererID);
        if (LaunchProgressChannel::Active && OpenGLContext::HasParallelShaderCompile())
        {
            while (!PollCompilationStatus())
            {
                LaunchProgressChannel::Pulse();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return;
        }
        // Force-complete: check link status (this blocks until the driver finishes).
        FinalizeAfterLink();
        OLO_CORE_INFO("EnsureLinked: Completed shader '{}', status={}", GetName(), static_cast<int>(m_CompilationStatus));
    }

    void OpenGLShader::ForceLinkAtUse() const
    {
        if (m_CompilationStatus != ShaderCompilationStatus::Compiling)
        {
            return;
        }
        // A link the driver already finished in the background, but nobody
        // polled yet, makes the use wait for nothing: finalized, not counted.
        auto* self = const_cast<OpenGLShader*>(this);
        if (self->PollCompilationStatus())
        {
            return;
        }
        // The GL analogue of a pipeline requested too late (#1345): counted
        // with the time the use blocked.
        const auto forcedStart = std::chrono::steady_clock::now();
        self->EnsureLinked();
        ShaderPreparationCounters::Get().AddLinkForcedAtUse(
            std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - forcedStart).count());
    }

    static bool VerifyProgramLink(GLenum const& program, const std::string& filePath)
    {
        int isLinked = 0;
        glGetError();
        glGetProgramiv(program, GL_LINK_STATUS, &isLinked);
        if (GL_FALSE == isLinked)
        {
            GLint maxLength = 0;
            glGetProgramiv(program, GL_INFO_LOG_LENGTH, &maxLength);

            std::vector<GLchar> infoLog(static_cast<sizet>(maxLength > 0 ? maxLength : 1));
            glGetProgramInfoLog(program, maxLength, nullptr, infoLog.data());

            OLO_CORE_CRITICAL("[OpenGL] Shader link failure for '{}': {}", filePath, infoLog.data());
            return false;
        }
        return true;
    }

    void OpenGLShader::CreateProgramFromGlslText()
    {
        m_IsGlslTextRoute = true;
        GLuint program = glCreateProgram();

        const std::filesystem::path cacheDirectory = Utils::GetCacheDirectory();
        const std::filesystem::path shaderFilePath = GetFilePath();
        // This route -- old AMD drivers, and every shader that names
        // OLO_GL_GLSL_ROUTE -- builds from m_VulkanSPIRV, which every route
        // populates; m_OpenGLSPIRV is absent on the AMD route, which never calls
        // CompileOrGetOpenGLBinaries. Hash the input it builds from (issue #906).
        const std::string contentHash = Utils::HashHexSpirvMap(m_VulkanSPIRV);
        const std::filesystem::path cachedPath =
            cacheDirectory / (shaderFilePath.filename().string() + "." + contentHash + ProgramBinaryCacheSuffix());
        bool disableCache = Utils::IsShaderCacheDisabled();

        // Shared with the non-AMD path: parse the framing, call glProgramBinary, and
        // soft-check GL_LINK_STATUS. This previously had its own hand-copied loader that
        // read the wrong byte count (issue #267) and used the fatal VerifyProgramLink for
        // a recoverable cache miss; routing through the shared helper fixes both.
        if (LoadProgramBinaryCache(program, contentHash))
        {
            FinalizeProgram(program, m_VulkanSPIRV);
            m_CompilationStatus = ShaderCompilationStatus::Ready;
            OLO_CORE_TRACE("Loaded shader program from binary cache: {0}", GetFilePath());
            return;
        }

        // Cache miss or invalid binary: recreate a clean program object before compiling.
        Shader::UnregisterProgram(program);
        glDeleteProgram(program);
        program = glCreateProgram();

        // ONE SLOT PER STAGE, up to every graphics stage. It held two, and a
        // tessellated program (the terrain, the water) wrote its third and
        // fourth shader ids past the end of the array on the stack.
        std::array<u32, kMaxGraphicsStages> glShadersIDs{};
        // Detached AND deleted: a detached shader object nobody deletes lives
        // until the context does.
        const auto releaseShaders = [&]()
        {
            for (const u32 id : glShadersIDs)
            {
                if (id != 0u)
                {
                    glDetachShader(program, id);
                    glDeleteShader(id);
                }
            }
            glShadersIDs.fill(0u);
        };
        bool compiled = false;
        try
        {
            compiled = CompileGlslTextStages(program, glShadersIDs);
        }
        catch (const std::exception& e)
        {
            OLO_CORE_ERROR("[OpenGL] GLSL translation failed for '{}': {}", GetFilePath(), e.what());
        }
        if (!compiled)
        {
            // SPIRV-Cross can reject a later stage after earlier ones have
            // attached. FinalizeProgram has not taken ownership yet.
            releaseShaders();
            Shader::UnregisterProgram(program);
            glDeleteProgram(program);
            m_CompilationStatus = ShaderCompilationStatus::Failed;
            return;
        }
        // Required by spec for glGetProgramBinary; prevents Mesa/radeonsi crash.
        glProgramParameteri(program, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
        const auto linkStart = std::chrono::steady_clock::now();
        glLinkProgram(program);
        ShaderPreparationCounters::Get().AddProgramLink(
            std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - linkStart).count());

        if (!VerifyProgramLink(program, GetFilePath()))
        {
            releaseShaders();
            Shader::UnregisterProgram(program);
            glDeleteProgram(program);
            m_CompilationStatus = ShaderCompilationStatus::Failed;
            return;
        }

        {
            GLint formats = 0;
            glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &formats);
            OLO_CORE_ASSERT(formats > 0, "Driver does not support binary format");
            Utils::CreateCacheDirectoryIfNeeded();
            GLint length = 0;
            glGetProgramiv(program, GL_PROGRAM_BINARY_LENGTH, &length);
            auto shaderData = std::vector<char>(length);
            u32 format = 0;
            glGetProgramBinary(program, length, nullptr, &format, shaderData.data());

            if (!disableCache)
            {
                std::ofstream out(cachedPath, std::ios::out | std::ios::binary);
                if (out.is_open())
                {
                    WriteProgramBinary(out, format, shaderData.data(), shaderData.size());
                    out.flush();
                    out.close();
                }
            }
        }

        releaseShaders();

        FinalizeProgram(program, m_VulkanSPIRV);
        m_CompilationStatus = ShaderCompilationStatus::Ready;
    }

    bool OpenGLShader::CompileGlslTextStages(GLenum const& program,
                                             std::array<u32, kMaxGraphicsStages>& glShadersIDs) const
    {
        int glShaderIDIndex = 0;
        if (m_VulkanSPIRV.size() > glShadersIDs.size())
        {
            OLO_CORE_CRITICAL("[OpenGL] '{}' has {} stages, more than a graphics program carries ({})", GetFilePath(),
                              m_VulkanSPIRV.size(), glShadersIDs.size());
            return false;
        }
        for (auto&& [stage, spirv] : m_VulkanSPIRV)
        {
            spirv_cross::CompilerGLSL glslCompiler(spirv.GetData(), static_cast<sizet>(spirv.Num()));

            // Configure compiler options to preserve names and bindings
            spirv_cross::CompilerGLSL::Options options;
            options.version = 450;
            options.es = false;
            options.vulkan_semantics = false;
            options.separate_shader_objects = false;
            options.enable_420pack_extension = true;
            glslCompiler.set_common_options(options);

            // ONLY WHAT THE STAGE USES. The driver's GLSL front end counts every
            // DECLARED uniform block against GL_MAX_<stage>_UNIFORM_BLOCKS, and
            // the terrain's fragment stage declares more than the 14 NVIDIA
            // allows through the shared includes, so it failed to link here
            // ("no buffers available for bindable uniform") while the SPIR-V
            // route linked it. Bindings are explicit, so dropping an unused
            // declaration changes nothing the program reads.
            glslCompiler.set_enabled_interface_variables(glslCompiler.get_active_interface_variables());

            // Try to preserve variable names by setting them explicitly
            auto resources = glslCompiler.get_shader_resources();
            for (const auto& ubo : resources.uniform_buffers)
            {
                // Try to preserve the original name if it exists
                std::string originalName = ubo.name;
                if (!originalName.empty() && originalName.find("_") != 0)
                {
                    glslCompiler.set_name(ubo.id, originalName);
                }
            }

            const auto source = glslCompiler.compile();

            u32 shader = glCreateShader(stage);

            const GLchar* const sourceCStr = source.c_str();
            glShaderSource(shader, 1, &sourceCStr, nullptr);

            const auto compileStart = std::chrono::steady_clock::now();
            glCompileShader(shader);
            ShaderPreparationCounters::Get().AddSourceCompile(
                std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - compileStart).count());

            int isCompiled = 0;
            glGetShaderiv(shader, GL_COMPILE_STATUS, &isCompiled);
            if (GL_FALSE == isCompiled)
            {
                int maxLength = 0;
                glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &maxLength);

                std::vector<char> infoLog(static_cast<sizet>(maxLength > 0 ? maxLength : 1));
                glGetShaderInfoLog(shader, maxLength, nullptr, infoLog.data());

                glDeleteShader(shader);

                OLO_CORE_CRITICAL("[OpenGL] Shader compilation failed for '{}' (stage {}): {}",
                                  GetFilePath(), Utils::GLShaderStageToString(stage), infoLog.data());

                return false;
            }
            glAttachShader(program, shader);
            glShadersIDs[glShaderIDIndex++] = shader;
        }
        return true;
    }

    bool OpenGLShader::Reflect(const GLenum stage, const TArray<u32>& shaderData)
    {
        const spirv_cross::Compiler compiler(shaderData.GetData(), static_cast<sizet>(shaderData.Num()));
        const spirv_cross::ShaderResources resources = compiler.get_shader_resources();

        OLO_CORE_TRACE("OpenGLShader::Reflect - {0} {1}", Utils::GLShaderStageToString(stage), GetFilePath());
        OLO_CORE_TRACE("    {0} uniform buffers", resources.uniform_buffers.size());
        OLO_CORE_TRACE("    {0} resources", resources.sampled_images.size());

        // Integrate with the resource registry for automatic resource discovery
        if (!m_ResourceRegistry.DiscoverResources(stage, std::span{ shaderData.GetData(), static_cast<sizet>(shaderData.Num()) }, GetFilePath()))
            return false;

        // Deferred-capability detection: scan fragment stage outputs for the
        // engine's G-Buffer MRT marker names. Any single match promotes the
        // shader to deferred-capable so Renderer3D routes it into ScenePass's
        // G-Buffer producer bucket instead of the forward-overlay fallback.
        // Markers are case-sensitive and match the opt-in prefix/sentinels
        // used across the current shader set (PBR_GBuffer*, Decal_GBuffer*,
        // Foliage_Instance_GBuffer, skybox / grid / light cube / terrain /
        // voxel GBuffer variants).
        if (stage == GL_FRAGMENT_SHADER)
        {
            // Reset before scanning so a Reload()/recompile that drops all
            // G-Buffer outputs correctly downgrades the shader from
            // deferred-capable to forward-only. Without this, a stale `true`
            // from a prior compile would persist for the lifetime of the
            // OpenGLShader instance.
            m_IsDeferredCapable = false;

            // Marker prefixes / full names. Using string_view to avoid
            // per-shader heap allocations; inputs from SPIR-V reflection
            // are plain std::string.
            constexpr std::string_view kGBufferPrefix = "o_GBuffer";
            static constexpr std::string_view kGBufferSentinels[] = {
                "gAlbedo", "gNormalRoughAO", "gEmissive"
            };
            for (const auto& out : resources.stage_outputs)
            {
                const std::string_view name = out.name;
                if (name.rfind(kGBufferPrefix, 0) == 0)
                {
                    m_IsDeferredCapable = true;
                    break;
                }
                bool matched = false;
                for (const auto& sentinel : kGBufferSentinels)
                {
                    if (name == sentinel)
                    {
                        matched = true;
                        break;
                    }
                }
                if (matched)
                {
                    m_IsDeferredCapable = true;
                    break;
                }
            }
            if (m_IsDeferredCapable)
            {
                OLO_CORE_TRACE("    detected G-Buffer fragment outputs -> IsDeferredCapable=true");
            }
        }

        // Keep existing debug logging for compatibility
        OLO_CORE_TRACE("Uniform buffers:");
        for (const auto& resource : resources.uniform_buffers)
        {
            const auto& bufferType = compiler.get_type(resource.base_type_id);
            sizet bufferSize = compiler.get_declared_struct_size(bufferType);
            u32 binding = compiler.get_decoration(resource.id, spv::DecorationBinding);
            sizet memberCount = bufferType.member_types.size();

            OLO_CORE_TRACE("  {0}", resource.name);
            OLO_CORE_TRACE("    Size = {0}", bufferSize);
            OLO_CORE_TRACE("    Binding = {0}", binding);
            OLO_CORE_TRACE("    Members = {0}", memberCount);

            // For the binding contract (FinalizeProgram). A block two stages
            // declare is one block; the same binding under another name or
            // size is a second one, and the contract tells them apart by size.
            const std::string_view blockName = resource.name;
            const auto blockSize = static_cast<u32>(bufferSize);
            const bool known = m_ReflectedUniformBlocks.ContainsByPredicate(
                [&](const OpenGLBlockContract::DeclaredBlock& block)
                { return block.Binding == binding && block.Size == blockSize && block.Name.ToView() == blockName; });
            if (!known && !blockName.empty())
                m_ReflectedUniformBlocks.Add({ .Binding = binding, .Size = blockSize, .Name = FString(blockName) });
        }
        return true;
    }

    void OpenGLShader::PublishProgram()
    {
        m_RHIHandle.Sync(RHI::ResourceKind::ShaderProgram, m_RendererID, RHI::Backend::OpenGL);

        // The tracker is keyed by shader address. Update the live object's
        // estimate only once the replacement has been accepted.
        if (m_TrackedAllocation)
        {
            OLO_TRACK_DEALLOC(this);
        }

        // CPU estimate (#1342): SPIR-V bytes plus one KiB for program metadata.
        // The driver exposes no measurement of the program's GPU footprint.
        sizet estimatedMemory = 1024;
        const auto& binaries = m_IsGlslTextRoute ? m_VulkanSPIRV : m_OpenGLSPIRV;
        for (const auto& [stage, spirv] : binaries)
        {
            estimatedMemory += spirv.Num() * sizeof(u32);
        }
        OLO_TRACK_CPU_ALLOC(this, estimatedMemory, RendererMemoryTracker::ResourceType::Shader,
                            GetName().empty() ? "OpenGL Shader" : GetName());
        m_TrackedAllocation = true;
    }

    void OpenGLShader::AdoptLinkedProgram(OpenGLShader& candidate)
    {
        // Give the old program to the candidate. Its destructor unregisters
        // the old id and defers deletion until in-flight draws have finished.
        // Keep our RHI identity so cached handles resolve to the new program.
        std::swap(m_RendererID, candidate.m_RendererID);

        m_OriginalSourceCode = std::move(candidate.m_OriginalSourceCode);
        m_OpenGLSourceCode = std::move(candidate.m_OpenGLSourceCode);
        m_VulkanSPIRV = std::move(candidate.m_VulkanSPIRV);
        m_OpenGLSPIRV = std::move(candidate.m_OpenGLSPIRV);
        m_ReflectedUniformBlocks = std::move(candidate.m_ReflectedUniformBlocks);
        m_IsDeferredCapable = candidate.m_IsDeferredCapable;
        m_WantsBindless = candidate.m_WantsBindless;
        m_IsBindlessVariant = candidate.m_IsBindlessVariant;
        m_ReadsMaterialHeapOffsets = candidate.m_ReadsMaterialHeapOffsets;
        m_WantsGlslRoute = candidate.m_WantsGlslRoute;
        m_IsGlslTextRoute = candidate.m_IsGlslTextRoute;
        m_VulkanCompileOk = candidate.m_VulkanCompileOk;
        m_OpenGLCompileOk = candidate.m_OpenGLCompileOk;

        m_ResourceRegistry.AdoptBindings(candidate.m_ResourceRegistry);
        if (m_ResourceRegistry.IsInitialized())
        {
            ShaderResourceRegistry::Register(m_RendererID, &m_ResourceRegistry);
        }
        else
        {
            // A pass-owned shader that failed at startup never went through
            // the factory's Ready path and has no library to poll it later.
            InitializeResourceRegistry(WeakRef<Shader>(this).Lock());
        }
        PublishProgram();
        m_CompilationStatus = ShaderCompilationStatus::Ready;
        MarkReloadSucceeded();
    }

    bool OpenGLShader::Reload()
    {
        // A nonzero id may still be linking. Finish the old program first so
        // failure retains its actual result, including a failed initial link.
        if (m_CompilationStatus == ShaderCompilationStatus::Compiling)
        {
            EnsureLinked();
        }

        [[maybe_unused]] const GLuint oldProgram = m_RendererID;
        OLO_SHADER_RELOAD_START(oldProgram);

        // Compile and reflect into a separate owner. Even a late link failure
        // must leave the live source, pack bytes and assigned resources intact.
        OpenGLShader candidate;
        bool success = false;
        try
        {
            candidate.m_Name = m_Name;
            candidate.m_FilePath = m_FilePath;
            candidate.PrepareCPU();
            candidate.FinalizeGL();
            if (candidate.m_CompilationStatus == ShaderCompilationStatus::Compiling)
            {
                candidate.EnsureLinked();
            }
            success = candidate.IsReady();
        }
        catch (const std::exception& e)
        {
            OLO_CORE_ERROR("Shader reload failed for '{}': {}", GetName(), e.what());
        }
        catch (...)
        {
            OLO_CORE_ERROR("Shader reload failed for '{}': unknown error", GetName());
        }

        // Both notifications refer to the old id, before it is retired.
        OLO_SHADER_RELOAD_END(oldProgram, success);
        if (success)
        {
            AdoptLinkedProgram(candidate);
        }
        return success;
    }

    void OpenGLShader::Bind() const
    {
        OLO_PROFILE_FUNCTION();

        // Lazy finalization: if the shader is still being linked asynchronously,
        // force-complete it now (one-time micro-stall on first bind).
        if (m_CompilationStatus == ShaderCompilationStatus::Compiling)
        {
            ForceLinkAtUse();
        }

        if (m_CompilationStatus != ShaderCompilationStatus::Ready)
            return;

        glUseProgram(m_RendererID);

        OpenGLBlockContract::NoteProgramBound(m_RendererID);

        // Record whether the program now in flight actually reads the descriptor
        // heap. The heap's enabled flag is global; this is per shader, because
        // the bindless route may have declined and fallen back. Without it,
        // RGCommandContext::BindTextureOrHeapOffset would skip the bind for a
        // program that reads sampler binding points (issue #691).
        Shader::SetBoundProgramBindless(m_IsBindlessVariant);
        Shader::SetBoundProgramMaterialOffsets(m_ReadsMaterialHeapOffsets);

        // Update profiler counters
        RendererProfiler::GetInstance().IncrementCounter(RendererProfiler::MetricType::ShaderBinds, 1);

        // Track shader binding
        OLO_SHADER_BIND(m_RendererID);
    }

    void OpenGLShader::Unbind() const
    {
        OLO_PROFILE_FUNCTION();

        glUseProgram(0);

        OpenGLBlockContract::NoteProgramBound(0);

        // No program is bound, so no program reads the heap. Bind() publishes
        // this flag and Unbind() has to retract it, or a bind issued between an
        // Unbind and the next Bind takes the heap path on the strength of a
        // program that is no longer in flight — recording an offset and skipping
        // the bind for nobody (issue #691).
        Shader::SetBoundProgramBindless(false);
        Shader::SetBoundProgramMaterialOffsets(false);
    }
    void OpenGLShader::SetInt(const std::string& name, const int value) const
    {
        OLO_PROFILE_FUNCTION();

        UploadUniformInt(name, value);
        OLO_SHADER_UNIFORM_SET(m_RendererID, name, ShaderDebugger::UniformType::Int);
    }

    void OpenGLShader::SetIntArray(const std::string& name, int* const values, const u32 count) const
    {
        UploadUniformIntArray(name, values, count);
        OLO_SHADER_UNIFORM_SET(m_RendererID, name, ShaderDebugger::UniformType::IntArray);
    }

    void OpenGLShader::SetFloat(const std::string& name, const f32 value) const
    {
        OLO_PROFILE_FUNCTION();

        UploadUniformFloat(name, value);
        OLO_SHADER_UNIFORM_SET(m_RendererID, name, ShaderDebugger::UniformType::Float);
    }

    void OpenGLShader::SetFloat2(const std::string& name, const glm::vec2& value) const
    {
        OLO_PROFILE_FUNCTION();

        UploadUniformFloat2(name, value);
        OLO_SHADER_UNIFORM_SET(m_RendererID, name, ShaderDebugger::UniformType::Float2);
    }

    void OpenGLShader::SetFloat3(const std::string& name, const glm::vec3& value) const
    {
        OLO_PROFILE_FUNCTION();

        UploadUniformFloat3(name, value);
        OLO_SHADER_UNIFORM_SET(m_RendererID, name, ShaderDebugger::UniformType::Float3);
    }

    void OpenGLShader::SetFloat4(const std::string& name, const glm::vec4& value) const
    {
        OLO_PROFILE_FUNCTION();

        UploadUniformFloat4(name, value);
        OLO_SHADER_UNIFORM_SET(m_RendererID, name, ShaderDebugger::UniformType::Float4);
    }

    void OpenGLShader::SetMat4(const std::string& name, const glm::mat4& value) const
    {
        OLO_PROFILE_FUNCTION();

        UploadUniformMat4(name, value);
        OLO_SHADER_UNIFORM_SET(m_RendererID, name, ShaderDebugger::UniformType::Mat4);
    }

    void OpenGLShader::UploadUniformInt(const std::string& name, const int value) const
    {
        const GLint location = glGetUniformLocation(m_RendererID, name.c_str());
        glUniform1i(location, value);
        OLO_SHADER_UNIFORM_SET(m_RendererID, name, ShaderDebugger::UniformType::Int);
    }

    void OpenGLShader::UploadUniformIntArray(const std::string& name, int const* const values, const u32 count) const
    {
        const GLint location = glGetUniformLocation(m_RendererID, name.c_str());
        glUniform1iv(location, count, values);
        OLO_SHADER_UNIFORM_SET(m_RendererID, name, ShaderDebugger::UniformType::IntArray);
    }

    void OpenGLShader::UploadUniformFloat(const std::string& name, const f32 value) const
    {
        const GLint location = glGetUniformLocation(m_RendererID, name.c_str());
        glUniform1f(location, value);
        OLO_SHADER_UNIFORM_SET(m_RendererID, name, ShaderDebugger::UniformType::Float);
    }

    void OpenGLShader::UploadUniformFloat2(const std::string& name, const glm::vec2& value) const
    {
        const GLint location = glGetUniformLocation(m_RendererID, name.c_str());
        glUniform2f(location, value.x, value.y);
        OLO_SHADER_UNIFORM_SET(m_RendererID, name, ShaderDebugger::UniformType::Float2);
    }

    void OpenGLShader::UploadUniformFloat3(const std::string& name, const glm::vec3& value) const
    {
        const GLint location = glGetUniformLocation(m_RendererID, name.c_str());
        glUniform3f(location, value.x, value.y, value.z);
        OLO_SHADER_UNIFORM_SET(m_RendererID, name, ShaderDebugger::UniformType::Float3);
    }

    void OpenGLShader::UploadUniformFloat4(const std::string& name, const glm::vec4& value) const
    {
        const GLint location = glGetUniformLocation(m_RendererID, name.c_str());
        glUniform4f(location, value.x, value.y, value.z, value.w);
        OLO_SHADER_UNIFORM_SET(m_RendererID, name, ShaderDebugger::UniformType::Float4);
    }

    void OpenGLShader::UploadUniformMat3(const std::string& name, const glm::mat3& matrix) const
    {
        const GLint location = glGetUniformLocation(m_RendererID, name.c_str());
        glUniformMatrix3fv(location, 1, GL_FALSE, glm::value_ptr(matrix));
        OLO_SHADER_UNIFORM_SET(m_RendererID, name, ShaderDebugger::UniformType::Mat3);
    }

    void OpenGLShader::UploadUniformMat4(const std::string& name, const glm::mat4& matrix) const
    {
        const GLint location = glGetUniformLocation(m_RendererID, name.c_str());
        glUniformMatrix4fv(location, 1, GL_FALSE, glm::value_ptr(matrix));
        OLO_SHADER_UNIFORM_SET(m_RendererID, name, ShaderDebugger::UniformType::Mat4);
    }

} // namespace OloEngine
