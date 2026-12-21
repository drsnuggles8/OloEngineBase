#include "OloEnginePCH.h"

#if OLO_WITH_VULKAN

#include "Platform/Vulkan/VulkanShader.h"
#include "OloEngine/Renderer/UniformBlockContract.h"

#include "Platform/Vulkan/VulkanAftermath.h"

#include "Platform/Vulkan/VulkanRecordingContext.h"
#include "Platform/Vulkan/VulkanBufferResources.h"
#include "Platform/Vulkan/VulkanDevice.h"
#include "Platform/Vulkan/VulkanPipelineBuilder.h"
#include "Platform/Vulkan/VulkanPipelinePrecache.h"
#include "Platform/Vulkan/VulkanShaderReflection.h"

// Shared preprocessing: the #include resolution (and its include-path capture
// for staleness) is shader-generic and deliberately reused from the GL class
// rather than reimplemented — OpenGLComputeShader set the precedent. This is a
// Platform-to-Platform include inside the backend layer, not a neutral-layer
// leak (the ratchet polices OloEngine/* → Platform/*, not backends helping
// each other).
#include "Platform/OpenGL/OpenGLShader.h"
#include "OloEngine/Core/Hash.h"
#include "OloEngine/Renderer/PipelineReadiness.h"
#include "OloEngine/Renderer/ShaderCachePaths.h"
#include "OloEngine/Renderer/ShaderRegistry.h"
#include "OloEngine/Renderer/ShaderSourceScan.h"
#include "OloEngine/Renderer/ShaderToolchainFloor.h"

#include <shaderc/shaderc.hpp>
#include <spirv_cross/spirv_cross.hpp>

#include <chrono>
#include <format>
#include <fstream>
#include <utility>

namespace OloEngine
{
    namespace
    {
        VulkanShader* s_CurrentlyBound = nullptr; // render thread only

        // Relocated behind OLO_SHADER_CACHE_DIR (issue #906) — see
        // ShaderCachePaths::Root() for the sharing rationale. This tier is
        // content-addressed (below), which is what makes sharing across
        // worktrees safe: an mtime-keyed cache moved here would invalidate
        // the shared store on every OTHER worktree's checkout.
        std::filesystem::path CacheDirectory()
        {
            return ShaderCachePaths::Root() / "vulkan";
        }

        // Text description of the shaderc options BuildFromSources applies
        // below (target env vulkan_1_4, SPIR-V 1.6, preserve bindings, no
        // auto-bind, debug info, source-controlled optimization, suppressed warnings, the
        // OLO_VULKAN macro) — hashed into the cache key alongside the source
        // (issue #906). MUST be updated alongside that options block, or a
        // changed option silently keeps reusing blobs compiled under the old
        // settings.
        constexpr std::string_view kOptionsDescriptor =
            "env=vulkan1.4;spirv=1.6;preserve_bindings=1;auto_bind_uniforms=0;"
            "debug_info=1;opt=performance;suppress_warnings=1;define=OLO_VULKAN=1";
        constexpr std::string_view kUnoptimizedOptionsDescriptor =
            "env=vulkan1.4;spirv=1.6;preserve_bindings=1;auto_bind_uniforms=0;"
            "debug_info=1;opt=zero;suppress_warnings=1;define=OLO_VULKAN=1";

        [[nodiscard]] const char* StageCacheExtension(VkShaderStageFlagBits stage)
        {
            // The shaderc target env is part of the name (ADR 0011 §3(b)):
            // this tier targets vulkan_1_4 and can never be confused with the
            // GL path's vulkan_1_2 tier.
            switch (stage)
            {
                case VK_SHADER_STAGE_VERTEX_BIT:
                    return ".cached_vulkan14.vert";
                case VK_SHADER_STAGE_FRAGMENT_BIT:
                    return ".cached_vulkan14.frag";
                case VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT:
                    return ".cached_vulkan14.tesc";
                case VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT:
                    return ".cached_vulkan14.tese";
                case VK_SHADER_STAGE_TASK_BIT_EXT:
                    return ".cached_vulkan14.task";
                case VK_SHADER_STAGE_MESH_BIT_EXT:
                    return ".cached_vulkan14.mesh";
                default:
                    OLO_CORE_ASSERT(false, "Unsupported shader stage");
                    return ".cached_vulkan14.unknown";
            }
        }

        [[nodiscard]] shaderc_shader_kind StageToShaderC(VkShaderStageFlagBits stage)
        {
            switch (stage)
            {
                case VK_SHADER_STAGE_VERTEX_BIT:
                    return shaderc_glsl_vertex_shader;
                case VK_SHADER_STAGE_FRAGMENT_BIT:
                    return shaderc_glsl_fragment_shader;
                case VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT:
                    return shaderc_glsl_tess_control_shader;
                case VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT:
                    return shaderc_glsl_tess_evaluation_shader;
                case VK_SHADER_STAGE_TASK_BIT_EXT:
                    return shaderc_glsl_task_shader;
                case VK_SHADER_STAGE_MESH_BIT_EXT:
                    return shaderc_glsl_mesh_shader;
                default:
                    // The ERROR is not redundant with the assert: OLO_ENABLE_ASSERTS
                    // is Debug-only, and without it an unknown stage would silently
                    // compile as a vertex shader and fail somewhere far downstream.
                    OLO_CORE_ERROR("VulkanShader: no shaderc kind for stage {:#x} — compiling as vertex will fail",
                                   static_cast<u32>(stage));
                    OLO_CORE_ASSERT(false, "Unsupported shader stage");
                    return shaderc_glsl_vertex_shader;
            }
        }

        [[nodiscard]] const char* StageName(VkShaderStageFlagBits stage)
        {
            switch (stage)
            {
                case VK_SHADER_STAGE_VERTEX_BIT:
                    return "vertex";
                case VK_SHADER_STAGE_FRAGMENT_BIT:
                    return "fragment";
                case VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT:
                    return "tess_control";
                case VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT:
                    return "tess_evaluation";
                case VK_SHADER_STAGE_TASK_BIT_EXT:
                    return "task";
                case VK_SHADER_STAGE_MESH_BIT_EXT:
                    return "mesh";
                default:
                    return "unknown";
            }
        }

        // #type splitting — mirrors OpenGLShader::PreProcess's marker set
        // (vertex, fragment|pixel, tess_control|tesscontrol,
        // tess_evaluation|tesseval; no geometry, compute lives elsewhere),
        // plus the two Vulkan-only markers task|mesh (VK_EXT_mesh_shader,
        // issue #813). The GL tier deliberately REJECTS those two — a
        // mesh-stage shader is only ever loaded behind the
        // RenderCommand::SupportsMeshShaders() gate, so it never reaches
        // OpenGLShader.
        [[nodiscard]] std::unordered_map<VkShaderStageFlagBits, std::string> SplitStages(const std::string& source)
        {
            std::unordered_map<VkShaderStageFlagBits, std::string> stages;
            static constexpr const char* kToken = "#type";
            const sizet tokenLength = std::strlen(kToken);

            sizet pos = source.find(kToken, 0);
            while (pos != std::string::npos)
            {
                const sizet eol = source.find_first_of("\r\n", pos);
                if (eol == std::string::npos)
                {
                    OLO_CORE_ERROR("VulkanShader: #type line has no newline");
                    break;
                }
                // Tolerate any run of spaces/tabs after #type (the GL
                // preprocessor accepts "#type  vertex"; acceptance must not
                // be backend-dependent).
                sizet begin = pos + tokenLength;
                while (begin < eol && (source[begin] == ' ' || source[begin] == '\t'))
                {
                    ++begin;
                }
                std::string type = source.substr(begin, eol - begin);
                // Trim trailing whitespace/CR.
                while (!type.empty() && (type.back() == ' ' || type.back() == '\r' || type.back() == '\t'))
                {
                    type.pop_back();
                }

                VkShaderStageFlagBits stage{};
                if (type == "vertex")
                    stage = VK_SHADER_STAGE_VERTEX_BIT;
                else if (type == "fragment" || type == "pixel")
                    stage = VK_SHADER_STAGE_FRAGMENT_BIT;
                else if (type == "tess_control" || type == "tesscontrol")
                    stage = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
                else if (type == "tess_evaluation" || type == "tesseval")
                    stage = VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
                else if (type == "task")
                    stage = VK_SHADER_STAGE_TASK_BIT_EXT;
                else if (type == "mesh")
                    stage = VK_SHADER_STAGE_MESH_BIT_EXT;
                else
                {
                    OLO_CORE_ERROR("VulkanShader: unknown #type '{}'", type);
                    return {};
                }

                const sizet nextLinePos = source.find_first_not_of("\r\n", eol);
                if (nextLinePos == std::string::npos)
                {
                    // A trailing #type with no body: record an empty stage —
                    // shaderc rejects it with a proper diagnostic instead of
                    // substr(npos) throwing out of the constructor.
                    stages[stage] = {};
                    break;
                }
                pos = source.find(kToken, nextLinePos);
                stages[stage] = (pos == std::string::npos)
                                    ? source.substr(nextLinePos)
                                    : source.substr(nextLinePos, pos - nextLinePos);
            }
            return stages;
        }

        [[nodiscard]] std::string ReadWholeFile(const std::string& filepath)
        {
            std::ifstream in(filepath, std::ios::in | std::ios::binary);
            if (!in)
            {
                OLO_CORE_ERROR("VulkanShader: could not open '{}'", filepath);
                return {};
            }
            in.seekg(0, std::ios::end);
            const auto size = in.tellg();
            if (size < 0)
            {
                OLO_CORE_ERROR("VulkanShader: could not size '{}'", filepath);
                return {};
            }
            std::string result(static_cast<sizet>(size), '\0');
            in.seekg(0, std::ios::beg);
            in.read(result.data(), static_cast<std::streamsize>(result.size()));
            return result;
        }

        [[nodiscard]] u64 VkHandleToKey(VkShaderModule module)
        {
            return reinterpret_cast<u64>(module); // NOLINT(performance-no-int-to-ptr) non-dispatchable handle is 64-bit
        }
    } // namespace

    namespace
    {
        // Does the ENTRY SHADER opt into the Vulkan material heap arm (ADR 0011
        // amendment (96))?
        //
        // BEFORE INCLUDES ARE SPLICED, and asking for a `#define` rather than a
        // mention. Both narrowings are load-bearing and each is independently
        // sufficient to prevent the same bug: PBRCommon.glsl TESTS this token with
        // `#ifdef` to pick its OLO_MAT_* spelling, and every caller below resolves
        // includes verbatim into the stage text before compiling. Asking the resolved
        // source whether it "mentions" the token was true for all 14 PBRCommon
        // includers while only 2 opt in — so 12 slot-based programs would have had
        // CommandDispatch::BindPBRTextures withhold their five material binds while
        // their SPIR-V still declared those bindings, rendering them untextured with
        // no error anywhere.
        [[nodiscard]] bool DeclaresMaterialHeapArm(const std::unordered_map<VkShaderStageFlagBits, std::string>& ownSources)
        {
            return std::ranges::any_of(ownSources,
                                       [](const auto& entry)
                                       {
                                           return ShaderSourceScan::DefinesOutsideComments(
                                               entry.second, ShaderSourceScan::kVulkanMaterialHeapReaderToken);
                                       });
        }
    } // namespace

    VulkanShader::VulkanShader(const std::string& filepath) : m_FilePath(filepath)
    {
        OLO_PROFILE_FUNCTION();

        m_Name = Shader::NameFromFilePath(filepath);

        // Reloadable by name, like OpenGLShader (issue #607). Before this a
        // Vulkan session's olo_shader_reload could reach only library shaders,
        // and listed no reloadable shader at all. Registered before the build
        // so a shader that fails at boot can be fixed on disk and reloaded.
        ShaderRegistry::Get().RegisterShader(GetName(), this);

        const std::string raw = ReadWholeFile(filepath);
        if (raw.empty())
        {
            m_Status = ShaderCompilationStatus::Failed;
            return;
        }

        // Split FIRST, then resolve includes per stage with a fresh include
        // set — two stages including the same header is normal, not circular
        // (the OpenGLShader::PreProcess ordering rule). Includes are spliced
        // verbatim into the stage text, so the content hash BuildFromSources
        // computes from it is already sensitive to an included header
        // changing (issue #906) — no separate include-path tracking needed.
        auto stages = SplitStages(raw);
        // Asked BEFORE the splice, for the reason DeclaresMaterialHeapArm gives.
        const bool readsMaterialHeapOffsets = DeclaresMaterialHeapArm(stages);
        for (auto& [stage, source] : stages)
        {
            source = OpenGLShader::ProcessIncludes(source, "");
        }

        if (BuildFromSources(stages, /*useCache=*/true, readsMaterialHeapOffsets))
        {
            m_Status = ShaderCompilationStatus::Ready;
            // The content hook for PSO precaching (#1345): the pipelines the
            // manifest knows for this shader are requested now, before a draw.
            VulkanPipelinePrecache::Get().OnShaderReady(*this);
        }
    }

    VulkanShader::VulkanShader(std::string name, const std::string& vertexSrc, const std::string& fragmentSrc)
        : m_Name(std::move(name))
    {
        OLO_PROFILE_FUNCTION();
        const bool readsMaterialHeapOffsets = DeclaresMaterialHeapArm({
            { VK_SHADER_STAGE_VERTEX_BIT, vertexSrc },
            { VK_SHADER_STAGE_FRAGMENT_BIT, fragmentSrc },
        });
        const std::unordered_map<VkShaderStageFlagBits, std::string> stages = {
            { VK_SHADER_STAGE_VERTEX_BIT, OpenGLShader::ProcessIncludes(vertexSrc, "") },
            { VK_SHADER_STAGE_FRAGMENT_BIT, OpenGLShader::ProcessIncludes(fragmentSrc, "") },
        };
        if (BuildFromSources(stages, /*useCache=*/false, readsMaterialHeapOffsets))
        {
            m_Status = ShaderCompilationStatus::Ready;
            VulkanPipelinePrecache::Get().OnShaderReady(*this);
        }
    }

    VulkanShader::~VulkanShader()
    {
        // First, before this address can be recycled (ShaderRegistry.h); the
        // precache tracks shaders by address for the same reason.
        ShaderRegistry::Get().UnregisterShader(this);
        VulkanPipelinePrecache::Get().OnShaderDestroyed(*this);
        if (s_CurrentlyBound == this)
        {
            s_CurrentlyBound = nullptr;
        }
        // Dependent pipelines are deferred-destroyed; modules may then go
        // immediately (the spec allows destroying a module once its pipelines
        // are created, and lazily-recreated pipelines belong to the NEW
        // modules after a reload).
        VulkanPipelineBuilder::Get().InvalidateShader(GetPipelineIndexKey());
        VulkanRootObjectRegistry::Get().Unregister(m_RHIHandle.Get());
        DestroyModules();
        m_RHIHandle.Reset();
    }

    std::filesystem::path VulkanShader::CachePathForStage(VkShaderStageFlagBits stage, const std::string& contentHash) const
    {
        return CacheDirectory() /
               (std::filesystem::path(GetFilePath()).filename().string() + "." + contentHash + StageCacheExtension(stage));
    }

    bool VulkanShader::BuildFromSources(const std::unordered_map<VkShaderStageFlagBits, std::string>& sources,
                                        bool useCache, bool readsMaterialHeapOffsets)
    {
        OLO_PROFILE_FUNCTION();
        auto* device = VulkanDevice::Get();
        if (device == nullptr)
        {
            OLO_CORE_ERROR("VulkanShader '{}': no live VulkanDevice", GetName());
            m_Status = ShaderCompilationStatus::Failed;
            return false;
        }
        if (sources.empty())
        {
            OLO_CORE_ERROR("VulkanShader '{}': no stages found", GetName());
            m_Status = ShaderCompilationStatus::Failed;
            return false;
        }

        std::error_code ec;
        if (useCache)
        {
            std::filesystem::create_directories(CacheDirectory(), ec); // best-effort
        }

        std::unordered_map<VkShaderStageFlagBits, TArray<u32>> spirv;
        for (const auto& [stage, source] : sources)
        {
            const bool disableOptimization = ShaderSourceScan::MentionsOutsideComments(source, "#pragma optimize(off)");
            const auto optionsDescriptor = disableOptimization ? kUnoptimizedOptionsDescriptor : kOptionsDescriptor;
            // Content-addressed key (issue #906): the preprocessed source plus
            // the effective shaderc option set below plus the stage. Existence
            // alone is validity — no mtime staleness check needed, and a
            // fresh worktree with byte-identical shaders lands on the exact
            // filename a warm cache already produced.
            const std::string contentHash =
                std::format("{:016x}", Hash::FNV1a64(source.data(), source.size(),
                                                     Hash::FNV1a64(optionsDescriptor.data(), optionsDescriptor.size(),
                                                                   Hash::FNV1a64(&stage, sizeof(stage)))));
            const auto cachePath = CachePathForStage(stage, contentHash);
            bool loaded = false;
            if (useCache && !GetFilePath().empty())
            {
                auto in = ShaderCachePaths::OpenStage(cachePath, std::ios::in | std::ios::binary | std::ios::ate);
                if (in)
                {
                    const auto size = static_cast<sizet>(in.tellg());
                    if (size > 0 && size % sizeof(u32) == 0 && size / sizeof(u32) <= static_cast<sizet>(std::numeric_limits<i32>::max()))
                    {
                        auto& data = spirv[stage];
                        data.SetNum(static_cast<i32>(size / sizeof(u32)));
                        in.seekg(0);
                        loaded = static_cast<bool>(in.read(reinterpret_cast<char*>(data.GetData()),
                                                           static_cast<std::streamsize>(size)));
                        if (!loaded)
                        {
                            spirv.erase(stage);
                        }
                    }
                }
            }
            if (loaded)
            {
                ShaderPreparationCounters::Get().AddSpirvCacheHit();
                continue;
            }

            // THE TOOLCHAIN FLOOR, checked AFTER the cache and only for a source
            // that reaches for it (issue #1139, amendment (97)). After the cache
            // because a warm `.cached_vulkan14.*` is already the SPIR-V this
            // compile would produce — refusing then would break a build that has
            // nothing left to compile. Source-gated because a below-floor
            // toolchain compiles every shader that does NOT declare
            // GL_EXT_descriptor_heap perfectly well, and refusing those would
            // widen a named diagnostic into a lie.
            if (ShaderToolchainFloor::RefuseIfBelowFloor(source, GetFilePath().empty() ? GetName() : GetFilePath()))
            {
                m_Status = ShaderCompilationStatus::Failed;
                return false;
            }

            // Options mirror the GL tier (OpenGLShader::CompileOrGetVulkanBinaries)
            // with two deliberate differences: the vulkan_1_4 target env
            // (§3(b) — this backend's own tier), and the OLO_VULKAN macro (the
            // one authoring-side switch, used by vertex-pulling stages).
            shaderc::Compiler compiler;
            shaderc::CompileOptions options;
            // The vulkan_1_4 enumerator exists only in SDK-current shaderc
            // (the Windows toolchain floor); an older system shaderc (Linux
            // CI) lacks the NAME but the encoding is fixed — env versions are
            // VK_MAKE_API_VERSION(0, major, minor, 0), i.e. (1<<22)|(4<<12)
            // for 1.4 (see shaderc/env.h). Runtime behaviour on an old
            // shaderc is moot: no ADR 0010 contract device exists on a box
            // whose toolchain predates the 1.4 SDK, so those builds only need
            // to COMPILE (the device-gated tests SKIP).
            constexpr auto kShadercEnvVulkan14 = static_cast<shaderc_env_version>((1u << 22) | (4u << 12));
            static_assert(static_cast<u32>(kShadercEnvVulkan14) == 0x00404000u,
                          "VK_MAKE_API_VERSION(0, 1, 4, 0) is a fixed encoding; if this trips, the "
                          "hand-encoding above no longer names Vulkan 1.4");
            options.SetTargetEnvironment(shaderc_target_env_vulkan, kShadercEnvVulkan14);
            // Pin the SPIR-V dialect EXPLICITLY rather than letting it be derived
            // from the env above. An older shaderc (Ubuntu's libshaderc 2023.8 on
            // the sanitizer runners) predates Vulkan 1.4 entirely: it accepts the
            // hand-encoded env version, fails to recognise it, and silently falls
            // back to a much older SPIR-V — which is a DIFFERENT dialect than the
            // one production ships, and too old to permit GL_EXT_mesh_shader at
            // all ("not supported for current targeted SPIR-V version"). Setting
            // the dialect directly is a no-op wherever the env is understood
            // (Vulkan 1.4 lowers to SPIR-V 1.6 anyway) and repairs the silent
            // divergence everywhere else. Hand-encoded for a WEAKER reason than
            // the env above — shaderc_spirv_version_1_6 does exist that far back
            // — purely so no toolchain floor can turn this into a build break;
            // SPIR-V version words are (major << 16) | (minor << 8).
            constexpr auto kShadercSpirv16 = static_cast<shaderc_spirv_version>((1u << 16) | (6u << 8));
            static_assert(static_cast<u32>(kShadercSpirv16) == 0x00010600u,
                          "SPIR-V version words are (major << 16) | (minor << 8)");
            options.SetTargetSpirv(kShadercSpirv16);
            options.SetPreserveBindings(true);
            options.SetAutoBindUniforms(false);
            options.SetGenerateDebugInfo();
            // Honor an explicit per-stage GLSL optimization opt-out. Large
            // ray-query call graphs can make the offline SPIR-V inliner expand
            // excessively; the driver still compiles the resulting SPIR-V.
            // The directive is part of the source-addressed cache key.
            options.SetOptimizationLevel(disableOptimization ? shaderc_optimization_level_zero : shaderc_optimization_level_performance);
            // Load-bearing, not cosmetic: shaderc's message parser asserts on
            // malformed glslang warning strings (same rule as the GL tier).
            options.SetSuppressWarnings();
            options.AddMacroDefinition("OLO_VULKAN", "1");

            const auto compileStart = std::chrono::steady_clock::now();
            const auto result = compiler.CompileGlslToSpv(source, StageToShaderC(stage),
                                                          GetFilePath().empty() ? GetName().c_str() : GetFilePath().c_str(),
                                                          options);
            ShaderPreparationCounters::Get().AddSourceCompile(
                std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - compileStart).count());
            if (result.GetCompilationStatus() != shaderc_compilation_status_success)
            {
                OLO_CORE_ERROR("VulkanShader '{}' ({} stage): {}", GetName(), StageName(stage), result.GetErrorMessage());
                m_Status = ShaderCompilationStatus::Failed;
                return false;
            }
            auto& data = spirv[stage];
            data = TArray<u32>(result.cbegin(), static_cast<i32>(result.cend() - result.cbegin()));

            if (useCache && !GetFilePath().empty())
            {
                std::ofstream out(cachePath, std::ios::out | std::ios::binary | std::ios::trunc);
                if (out)
                {
                    out.write(reinterpret_cast<const char*>(data.GetData()),
                              static_cast<std::streamsize>(data.Num() * sizeof(u32)));
                }
            }
        }

        // Modules and reflection are built into LOCALS and committed only
        // when everything succeeded: a partial failure on a Reload must leave
        // m_Bindings describing the modules still in use — the root-data
        // layout is derived from GetBindings(), and a mismatch writes offsets
        // the executing SPIR-V does not read (silently, via memcpy).
        std::unordered_map<VkShaderStageFlagBits, VkShaderModule> newModules;
        const auto destroyNewModules = [&]
        {
            for (auto& [stage, module] : newModules)
            {
                if (module != VK_NULL_HANDLE)
                {
                    vkDestroyShaderModule(device->GetDevice(), module, nullptr);
                }
            }
            newModules.clear();
        };
        for (const auto& [stage, data] : spirv)
        {
            VkShaderModuleCreateInfo moduleInfo{};
            moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            moduleInfo.codeSize = data.Num() * sizeof(u32);
            moduleInfo.pCode = data.GetData();
            VkShaderModule module = VK_NULL_HANDLE;
            const auto moduleStart = std::chrono::steady_clock::now();
            const VkResult moduleResult = vkCreateShaderModule(device->GetDevice(), &moduleInfo, nullptr, &module);
            ShaderPreparationCounters::Get().AddModuleCreate(
                std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - moduleStart).count());
            if (moduleResult != VK_SUCCESS)
            {
                OLO_CORE_ERROR("VulkanShader '{}': vkCreateShaderModule failed ({} stage)", GetName(), StageName(stage));
                destroyNewModules();
                m_Status = ShaderCompilationStatus::Failed;
                return false;
            }
            newModules[stage] = module;
            // So a device fault can name this shader instead of a bare hash
            // (issue #1198). No-op unless Aftermath crash dumps are armed.
            VulkanAftermath::RegisterShaderBinary((GetName() + ":" + StageName(stage)).c_str(), data.GetData(),
                                                  data.Num() * sizeof(u32));
        }

        // Reflection (spirv_cross can throw on a corrupt cached blob — that
        // too must not tear the committed state).
        auto oldBindings = std::move(m_Bindings);
        const bool oldDeferredCapable = m_IsDeferredCapable;
        m_Bindings.Reset();
        m_IsDeferredCapable = false;
        try
        {
            for (const auto& [stage, data] : spirv)
            {
                ReflectStage(stage, data);
            }
        }
        catch (const std::exception& e)
        {
            OLO_CORE_ERROR("VulkanShader '{}': reflection failed ({})", GetName(), e.what());
            destroyNewModules();
            m_Bindings = std::move(oldBindings);
            m_IsDeferredCapable = oldDeferredCapable;
            m_Status = ShaderCompilationStatus::Failed;
            return false;
        }

        // Commit — nothing below can fail.
        //
        // THE MATERIAL HEAP ARM FLAG COMMITS HERE, with everything else, and not where
        // it is computed (ADR 0011 amendment (96)). A failed Reload keeps the previous
        // modules, so every piece of committed state must keep describing THOSE — the
        // reason m_Bindings and m_IsDeferredCapable are restored above. Assigning this
        // at the top of the function left it describing source that did not compile:
        // an edit that both drops the token and breaks the GLSL would publish `false`
        // while converted modules still execute, so CommandDispatch would issue the
        // five material binds against SPIR-V that has no material bindings and write
        // the engine-heap arm's lanes. The reverse edit withholds the binds from an
        // unconverted program. Both render a wrong image with no error.
        m_ReadsMaterialHeapOffsets = readsMaterialHeapOffsets;
        m_SPIRV = std::move(spirv);
        m_Modules = std::move(newModules);
        m_HasMeshStage = m_Modules.contains(VK_SHADER_STAGE_MESH_BIT_EXT);
        // The bindings just changed hands: any cached root layout describes
        // the OLD reflection and must rebuild on next use (#691).
        m_RootLayout.reset();
        m_RootLayoutBuilt.store(false, std::memory_order_release);

        // Identity: minted once, survives Reload (amendment (12) — the
        // reverse-index key and every cached reference stay valid while the
        // modules behind them are replaced).
        // Preference order vertex → mesh → whatever exists: a mesh-pipeline
        // shader (#813) has no vertex stage, and "first entry of an unordered
        // map" is not a stable identity source across Reloads.
        auto identityIt = m_Modules.find(VK_SHADER_STAGE_VERTEX_BIT);
        if (identityIt == m_Modules.end())
        {
            identityIt = m_Modules.find(VK_SHADER_STAGE_MESH_BIT_EXT);
        }
        const u64 native = identityIt != m_Modules.end() ? VkHandleToKey(identityIt->second)
                                                         : VkHandleToKey(m_Modules.begin()->second);
        m_RHIHandle.Sync(RHI::ResourceKind::ShaderProgram, native, RHI::Backend::Vulkan);
        // Root-object registration so BindShaderProgram packets can resolve
        // the handle back to this shader (#691). Identity survives
        // Reload, so re-registering refreshes the same entry.
        VulkanRootObjectRegistry::Get().Register(m_RHIHandle.Get(), VulkanRootObjectKind::Shader, this);
        return true;
    }

    const VulkanRootDataLayout& VulkanShader::GetRootDataLayout()
    {
        // Fast path: built and published. The acquire pairs with the release
        // below so a worker that sees the flag also sees the layout's bytes.
        if (!m_RootLayoutBuilt.load(std::memory_order_acquire))
        {
            const std::scoped_lock lock(m_RootLayoutMutex);
            if (!m_RootLayoutBuilt.load(std::memory_order_relaxed))
            {
                m_RootLayout = std::make_unique<VulkanRootDataLayout>(VulkanRootDataLayout::Build(std::span{ m_Bindings.GetData(), static_cast<sizet>(m_Bindings.Num()) }));
                m_RootLayoutBuilt.store(true, std::memory_order_release);
            }
        }
        return *m_RootLayout;
    }

    void VulkanShader::ReflectStage(VkShaderStageFlagBits stage, const TArray<u32>& spirv)
    {
        const spirv_cross::Compiler compiler(spirv.GetData(), static_cast<sizet>(spirv.Num()));
        const spirv_cross::ShaderResources resources = compiler.get_shader_resources();

        const auto append = [&](const spirv_cross::Resource& resource, VulkanShaderBinding::Kind kind)
        {
            const u32 set = compiler.get_decoration(resource.id, spv::DecorationDescriptorSet);
            const u32 binding = compiler.get_decoration(resource.id, spv::DecorationBinding);
            for (auto& existing : m_Bindings)
            {
                if (existing.Set == set && existing.Binding == binding && existing.BindingKind == kind)
                {
                    existing.Stages |= static_cast<VkShaderStageFlags>(stage);
                    return;
                }
            }
            // Image dimensionality for the unfed-binding null-texture
            // fallback (#691) — the null view type must match the
            // sampler declaration.
            auto imageDim = VulkanShaderBinding::TexDim::Tex2D;
            // Declared array length (#1078) — shared with the compute
            // reflector so the two cannot drift.
            const u32 arrayCount = VulkanReflection::ReflectBindingArrayCount(compiler, resource, GetName().c_str());
            if (kind == VulkanShaderBinding::Kind::CombinedImageSampler ||
                kind == VulkanShaderBinding::Kind::StorageImage)
            {
                const auto& type = compiler.get_type(resource.type_id);
                switch (type.image.dim)
                {
                    case spv::DimCube:
                        imageDim = type.image.arrayed ? VulkanShaderBinding::TexDim::TexCubeArray
                                                      : VulkanShaderBinding::TexDim::TexCube;
                        break;
                    case spv::Dim3D:
                        imageDim = VulkanShaderBinding::TexDim::Tex3D;
                        break;
                    default:
                        // Preserve multisampling (sampler2DMS) instead of
                        // collapsing it to Tex2D — the null fallback has no MS
                        // image and must know to refuse (review finding).
                        if (type.image.ms)
                            imageDim = type.image.arrayed ? VulkanShaderBinding::TexDim::Tex2DMSArray
                                                          : VulkanShaderBinding::TexDim::Tex2DMS;
                        else
                            imageDim = type.image.arrayed ? VulkanShaderBinding::TexDim::Tex2DArray
                                                          : VulkanShaderBinding::TexDim::Tex2D;
                        break;
                }
            }
            u32 blockSize = 0;
            u32 blockNameHash = 0;
            if (kind == VulkanShaderBinding::Kind::UniformBuffer)
            {
                blockSize = static_cast<u32>(compiler.get_declared_struct_size(compiler.get_type(resource.base_type_id)));
                blockNameHash = BindingContract::HashBlockName(resource.name);
                if (blockNameHash == 0u)
                {
                    // BindingContract::Check judges such a block on its byte
                    // range alone. Not silently: SPIR-V compiled without debug
                    // names would switch the layout check off for every block.
                    OLO_CORE_ERROR("[BindingContract] '{}' reads a uniform block at binding {} ({} B) that its SPIR-V does not "
                                   "name. Its reads are checked for size only, not for layout.",
                                   GetName(), binding, blockSize);
                }
            }
            m_Bindings.Add(VulkanShaderBinding{ .Set = set,
                                                .Binding = binding,
                                                .BindingKind = kind,
                                                .ImageDim = imageDim,
                                                .Stages = static_cast<VkShaderStageFlags>(stage),
                                                .ArrayCount = arrayCount,
                                                .BlockSize = blockSize,
                                                .BlockNameHash = blockNameHash,
                                                .Name = resource.name });
        };

        for (const auto& resource : resources.uniform_buffers)
        {
            append(resource, VulkanShaderBinding::Kind::UniformBuffer);
        }
        for (const auto& resource : resources.storage_buffers)
        {
            append(resource, VulkanShaderBinding::Kind::StorageBuffer);
        }
        for (const auto& resource : resources.sampled_images)
        {
            append(resource, VulkanShaderBinding::Kind::CombinedImageSampler);
        }
        for (const auto& resource : resources.storage_images)
        {
            append(resource, VulkanShaderBinding::Kind::StorageImage);
        }

        // Deferred-capability marker set — mirrors OpenGLShader::Reflect's
        // criteria (pinned against the raw-GLSL scan by
        // ShaderDeferredCapabilityTest on the GL side).
        if (stage == VK_SHADER_STAGE_FRAGMENT_BIT)
        {
            for (const auto& output : resources.stage_outputs)
            {
                const std::string& name = output.name;
                if (name.rfind("o_GBuffer", 0) == 0 || name == "gAlbedo" || name == "gNormalRoughAO" ||
                    name == "gEmissive")
                {
                    m_IsDeferredCapable = true;
                    break;
                }
            }
        }
    }

    void VulkanShader::DestroyModules()
    {
        auto* device = VulkanDevice::Get();
        for (auto& [stage, module] : m_Modules)
        {
            if (module != VK_NULL_HANDLE && device != nullptr)
            {
                vkDestroyShaderModule(device->GetDevice(), module, nullptr);
            }
        }
        m_Modules.clear();
    }

    VkShaderModule VulkanShader::GetModule(VkShaderStageFlagBits stage) const
    {
        const auto it = m_Modules.find(stage);
        return it != m_Modules.end() ? it->second : VK_NULL_HANDLE;
    }

    void VulkanShader::Bind() const
    {
        // No program object to bind — the pipeline binds at draw time. Record
        // the selection for the draw-time pipeline lookup.
        // A RecordParallel item binds into ITS context's slot (#806): the
        // draw-time lookup on that worker reads the same slot, and the
        // process-wide selection stays what the render thread last bound.
        if (VulkanWorkerRecordingContext* worker = CurrentVulkanWorkerContext(); worker != nullptr)
        {
            worker->CurrentShader = const_cast<VulkanShader*>(this);
        }
        else
        {
            s_CurrentlyBound = const_cast<VulkanShader*>(this);
        }
        // The heap-binding seam forks on the PROCESS-GLOBAL bindless flag
        // (Shader::IsBoundProgramBindless), which every GL bind sets for its
        // program. OLO_BINDLESS never travels the Vulkan route, so a Vulkan
        // bind must clear it — otherwise a backend swap after a GL suite whose
        // LAST bound program was bindless leaves the flag stale-true, and the
        // HeapBinding::BindTextureOrOffset fallbacks inside shared pass bodies
        // (ParticleBatchRenderer, FoliageRenderer, VirtualGeometryPass) route
        // into the offset path with no heap staged (#691).
        // The broad bindless flag remains render-thread state. The material
        // offset flag is recording-thread state: CommandDispatch reads it
        // inside each item when it builds the material UBO. Without publishing
        // it here, a heap-reading shader receives zero texture offsets.
        if (CurrentVulkanWorkerContext() != nullptr)
        {
            SetBoundProgramMaterialOffsets(m_ReadsMaterialHeapOffsets);
            return;
        }
        SetBoundProgramBindless(false);
        // Its SIBLING flag is no longer always false here (ADR 0011 amendment
        // (96)). CommandDispatch::BindPBRTextures SKIPS the five material texture
        // binds whenever this reads true, and on this backend that is now RIGHT
        // for a shader carrying OLO_MATERIAL_VULKAN_HEAP_READER — its five
        // material bindings are not in the SPIR-V, so the binds would have nothing
        // to land on and the offsets in the material UBO are what it reads.
        //
        // It is still WRITTEN on every bind rather than only when true, which is
        // the half that was load-bearing before and still is: a stale true
        // left by the previously bound program on this recording thread —
        // a GL bindless bind before a backend swap (#691), or a converted material
        // shader before an unconverted one — withholds the five binds from a
        // program that needs them and renders every mesh with null material lanes,
        // with no error anywhere.
        SetBoundProgramMaterialOffsets(m_ReadsMaterialHeapOffsets);
    }

    void VulkanShader::Unbind() const
    {
        // Only the current shader may clear this recording thread's selection.
        // A stale Unbind from an earlier shader must preserve the newer bind.
        if (VulkanWorkerRecordingContext* worker = CurrentVulkanWorkerContext(); worker != nullptr)
        {
            if (worker->CurrentShader == this)
            {
                worker->CurrentShader = nullptr;
                SetBoundProgramMaterialOffsets(false);
            }
            return;
        }
        if (s_CurrentlyBound == this)
        {
            s_CurrentlyBound = nullptr;
            SetBoundProgramBindless(false);
            SetBoundProgramMaterialOffsets(false);
        }
    }

    VulkanShader* VulkanShader::GetCurrentlyBound()
    {
        if (const VulkanWorkerRecordingContext* worker = CurrentVulkanWorkerContext(); worker != nullptr)
        {
            return worker->CurrentShader;
        }
        return s_CurrentlyBound;
    }

    bool VulkanShader::Reload()
    {
        OLO_PROFILE_FUNCTION();
        if (GetFilePath().empty())
        {
            return true; // Source-string shaders have nothing to re-read; the live modules stay live.
        }

        const std::string raw = ReadWholeFile(GetFilePath());
        if (raw.empty())
        {
            OLO_CORE_ERROR("VulkanShader '{}': reload read nothing from '{}' — keeping the previous modules", GetName(),
                           GetFilePath());
            return false;
        }
        auto stages = SplitStages(raw);
        // Asked BEFORE the splice, as in the constructor — a reload that read the
        // resolved text would opt every PBRCommon includer into the arm.
        const bool readsMaterialHeapOffsets = DeclaresMaterialHeapArm(stages);
        for (auto& [stage, source] : stages)
        {
            source = OpenGLShader::ProcessIncludes(source, "");
        }

        // Dependent pipelines are invalidated only AFTER a successful rebuild
        // (deferred destruction, §3(d)); the old modules keep the
        // failed-reload path safe — only on success do they get replaced.
        const ShaderCompilationStatus previousStatus = m_Status;
        auto oldModules = std::move(m_Modules);
        m_Modules.clear();
        if (!BuildFromSources(stages, /*useCache=*/true, readsMaterialHeapOffsets))
        {
            // Failed reload: keep the old modules and pipelines working (the
            // GL path's restore rule) — and the old STATUS: forcing Ready on
            // a shader that never built would let the pilot accept a
            // zero-module shader.
            m_Modules = std::move(oldModules);
            m_Status = previousStatus;
            OLO_CORE_ERROR("VulkanShader '{}': reload failed — keeping the previous modules", GetName());
            return false;
        }

        // InvalidateShader also waits out any precache creation still reading
        // the old modules, so destroying them below is safe (#1345).
        TArray<VulkanPipelineBuilder::Key> invalidatedKeys;
        const sizet invalidated = VulkanPipelineBuilder::Get().InvalidateShader(GetPipelineIndexKey(), &invalidatedKeys);
        m_PipelinesInvalidatedByLastReload = static_cast<u32>(invalidated);
        auto* device = VulkanDevice::Get();
        for (auto& [stage, module] : oldModules)
        {
            if (module != VK_NULL_HANDLE && device != nullptr)
            {
                vkDestroyShaderModule(device->GetDevice(), module, nullptr);
            }
        }
        m_Status = ShaderCompilationStatus::Ready;
        // Dependent pipelines are re-requested against the new modules, so a
        // reload is re-prepared off the draw threads instead of hitching the
        // next frame (#1345); a draw that arrives first still recreates lazily.
        VulkanPipelinePrecache::Get().OnShaderReloaded(*this, invalidatedKeys);
        OLO_CORE_INFO("VulkanShader '{}': reloaded ({} dependent pipeline(s) invalidated, re-requested)",
                      GetName(), invalidated);
        MarkReloadSucceeded();
        return true;
    }

    ShaderPipelineState VulkanShader::GetPipelineState() const
    {
        const auto pipelines = VulkanPipelineBuilder::Get().GetShaderPipelines(GetPipelineIndexKey());
        ShaderPipelineState state;
        state.Tracked = true;
        state.InvalidatedByLastReload = m_PipelinesInvalidatedByLastReload;
        state.Live = static_cast<u32>(pipelines.Live);
        state.CreationFailed = pipelines.Failed;
        if (pipelines.Failed)
        {
            state.CreationFailure = FString(std::format("vkCreateGraphicsPipelines returned VkResult {} for '{}'",
                                                        static_cast<int>(pipelines.LastFailure), GetName()));
        }
        return state;
    }

    // Default-block uniforms do not exist on this backend (see header).
    void VulkanShader::SetInt(const std::string&, int) const {}
    void VulkanShader::SetIntArray(const std::string&, int*, u32) const {}
    void VulkanShader::SetFloat(const std::string&, f32) const {}
    void VulkanShader::SetFloat2(const std::string&, const glm::vec2&) const {}
    void VulkanShader::SetFloat3(const std::string&, const glm::vec3&) const {}
    void VulkanShader::SetFloat4(const std::string&, const glm::vec4&) const {}
    void VulkanShader::SetMat4(const std::string&, const glm::mat4&) const {}
} // namespace OloEngine

#endif // OLO_WITH_VULKAN
