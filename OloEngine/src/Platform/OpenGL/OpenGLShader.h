#pragma once
#include <span>
#include "OloEngine/Core/Timer.h"
#include "OloEngine/Renderer/RHI/RHIResourceRegistry.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/ShaderResourceRegistry.h"
#include "Platform/OpenGL/OpenGLBlockContract.h"
#include <glm/glm.hpp>
#include <atomic>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace OloEngine
{
    class OpenGLShader : public Shader
    {
        using GLenum = unsigned int;

      public:
        OpenGLShader(const std::string& filepath);
        OpenGLShader(std::string name, std::string_view vertexSrc, std::string_view fragmentSrc);
        ~OpenGLShader() override;

        void Bind() const override;
        void Unbind() const override;

        void SetInt(const std::string& name, int value) const override;
        void SetIntArray(const std::string& name, int* values, u32 count) const override;
        void SetFloat(const std::string& name, f32 value) const override;
        void SetFloat2(const std::string& name, const glm::vec2& value) const override;
        void SetFloat3(const std::string& name, const glm::vec3& value) const override;
        void SetFloat4(const std::string& name, const glm::vec4& value) const override;
        void SetMat4(const std::string& name, const glm::mat4& value) const override;

        [[nodiscard]] u32 GetRendererID() const override
        {
            // If async link hasn't completed yet, block-finalize before returning the ID.
            // This protects code paths (e.g. command dispatch) that use the raw program ID
            // without going through Bind().
            if (m_CompilationStatus == ShaderCompilationStatus::Compiling)
            {
                ForceLinkAtUse();
            }
            return m_RendererID;
        }

        [[nodiscard]] RHI::ResourceHandle GetRHIHandle() const override
        {
            // Same block-finalize as GetRendererID above: the handle is only
            // minted once EnsureLinked has produced a program to mint it for, so
            // an async-compiling shader must be forced to completion first or
            // this hands back the null handle.
            if (m_CompilationStatus == ShaderCompilationStatus::Compiling)
            {
                ForceLinkAtUse();
            }
            return m_RHIHandle.Get();
        }
        [[nodiscard("Store this!")]] std::string GetName() const override
        {
            return m_Name.ToStdString();
        }
        [[nodiscard("Store this!")]] std::string GetFilePath() const override
        {
            return m_FilePath.ToStdString();
        }

        bool Reload() override;

        /// True when the program reached the driver as SPIRV-Cross GLSL text
        /// (CreateProgramFromGlslText) rather than glShaderBinary SPIR-V: old AMD
        /// drivers, and every shader that names OLO_GL_GLSL_ROUTE.
        [[nodiscard]] bool IsGlslTextRoute() const
        {
            return m_IsGlslTextRoute;
        }

        /// True when the heap was enabled at compile time and the source opts in
        /// to the bindless route (WantsBindlessVariant). Compare with
        /// Shader::IsProgramBindless(GetRendererID()): a program that asked and did not get it fell back
        /// to the slot-based route because the driver rejected its raw GLSL.
        [[nodiscard]] bool RequestedBindlessVariant() const
        {
            return m_WantsBindless;
        }

        // --- Async compilation status (override base class) ---
        [[nodiscard]] ShaderCompilationStatus GetCompilationStatus() const override
        {
            return m_CompilationStatus;
        }
        // IsReady opportunistically polls async link completion when called.
        // Without this, shaders that aren't tracked by ShaderLibrary (e.g.
        // owned directly by a render pass) stay in Compiling forever because
        // ShaderLibrary::PollPendingShaders only iterates library-registered
        // shaders. Mirrors the GetRendererID() const_cast → EnsureLinked
        // pattern below; same single-threaded GL context assumption applies.
        [[nodiscard]] bool IsReady() const override
        {
            if (m_CompilationStatus == ShaderCompilationStatus::Compiling)
                const_cast<OpenGLShader*>(this)->PollCompilationStatus();
            return m_CompilationStatus == ShaderCompilationStatus::Ready;
        }
        bool PollCompilationStatus() override;
        void EnsureLinked() override;

        // Populated during SPIR-V reflection (Reflect()) by scanning the
        // fragment stage's declared outputs for G-Buffer MRT markers.
        // Stable once IsReady() returns true — Reflect() runs before the
        // program is marked Ready.
        [[nodiscard]] bool IsDeferredCapable() const override
        {
            return m_IsDeferredCapable;
        }

        // Resource registry access (override base class virtual methods)
        ShaderResourceRegistry* GetResourceRegistry() override
        {
            return &m_ResourceRegistry;
        }
        const ShaderResourceRegistry* GetResourceRegistry() const override
        {
            return &m_ResourceRegistry;
        }

        void UploadUniformInt(const std::string& name, int value) const;
        void UploadUniformIntArray(const std::string& name, int const* values, u32 count) const;
        void UploadUniformFloat(const std::string& name, f32 value) const;
        void UploadUniformFloat2(const std::string& name, const glm::vec2& value) const;
        void UploadUniformFloat3(const std::string& name, const glm::vec3& value) const;
        void UploadUniformFloat4(const std::string& name, const glm::vec4& value) const;

        void UploadUniformMat3(const std::string& name, const glm::mat3& matrix) const;
        void UploadUniformMat4(const std::string& name, const glm::mat4& matrix) const;

        // Initialize resource registry (called after shader is fully constructed)
        void InitializeResourceRegistry(const Ref<Shader>& shaderRef);

        // SPIR-V data access (for shader pack serialization)
        [[nodiscard]] const std::unordered_map<GLenum, TArray<u32>>& GetVulkanSPIRV() const
        {
            return m_VulkanSPIRV;
        }
        [[nodiscard]] const std::unordered_map<GLenum, TArray<u32>>& GetOpenGLSPIRV() const
        {
            return m_OpenGLSPIRV;
        }

        // Content-addressed identity for a shader FILE (issue #908), reusing the
        // exact ingredients (preprocessed per-stage source + the Vulkan AND
        // OpenGL tiers' compiler options — see VulkanTierOptions::Descriptor /
        // OpenGLTierOptions::Descriptor) the #906 SPIR-V cache already hashes
        // on. This is what ShaderPack keys its entries by: two callers that
        // get the same string back are guaranteed to compile to the same
        // bytes, so a mismatch is a definite miss, never a maybe. Reads and
        // preprocesses `filepath` fresh — no GL call, no compile, safe from
        // any thread and safe with no GL context at all (a CI bake runner has
        // none). Returns an empty string if the file can't be read or produces
        // no compilable stages.
        //
        // A FRESH re-read: for a shader that was already compiled (its
        // GetOriginalSourceCode() below is non-empty), prefer
        // ComputeContentHashFromSources(GetOriginalSourceCode()) instead — see
        // its comment for why re-reading from disk here can TOCTOU-desync the
        // hash from the SPIR-V it is meant to describe.
        [[nodiscard]] static std::string ComputeContentHash(const std::string& filepath);

        // Same hash, computed from ALREADY-preprocessed source rather than
        // re-reading the file. Use this when packing an already-compiled
        // shader (ShaderPack::CreateFromLibraries): hashing
        // GetOriginalSourceCode() — the exact text that produced the
        // in-memory SPIR-V — instead of re-reading the file from disk closes
        // a TOCTOU window a fresh ComputeContentHash(filepath) call has (issue
        // #908 review): if the file on disk changed between compile and pack,
        // a fresh re-read would hash the NEW text while still packing the OLD
        // (in-memory) SPIR-V, so a later hash comparison against the (by-then
        // also new) on-disk text would falsely validate stale bytes.
        [[nodiscard]] static std::string ComputeContentHashFromSources(
            const std::unordered_map<GLenum, std::string>& preprocessedSources);

        // Does an AMD driver reporting this GL_VERSION take the GLSL text route
        // (#1516)? A Mesa before 23.5.2 cannot take the SPIR-V route. The
        // version is the one after "Mesa ", so a git build's trailing
        // "(git-...)" does not hide it; a non-Mesa string is read from its last
        // token. A string with no readable version keeps the text route.
        [[nodiscard]] static bool AmdGlVersionTakesGlslTextRoute(std::string_view glVersion);

        // The preprocessed per-stage source that produced this shader's
        // compiled SPIR-V (issue #908: the input to
        // ComputeContentHashFromSources above). Empty until PrepareCPU() has
        // run.
        [[nodiscard]] std::unordered_map<GLenum, std::string> GetOriginalSourceCode() const
        {
            std::unordered_map<GLenum, std::string> source;
            for (const auto& [stage, text] : m_OriginalSourceCode)
            {
                source.emplace(stage, text.ToStdString());
            }
            return source;
        }

        // Shared with compute shaders. Missing includes emit a GLSL #error.
        static std::string ProcessIncludes(const std::string& source, const std::string& directory = "");

        // Create a shader from pre-compiled SPIR-V data (loaded from a shader pack).
        // Skips file I/O, preprocessing, and SPIR-V compilation entirely.
        static Ref<Shader> CreateFromPackData(
            const std::string& name,
            const std::string& filepath,
            std::unordered_map<GLenum, TArray<u32>> vulkanSPIRV,
            std::unordered_map<GLenum, TArray<u32>> openGLSPIRV);

        // --- Batch loading with cross-shader CPU parallelism (issue #907) ---
        // See Shader::PrepareBatch/FinalizeBatch for the two-phase contract.
        // PrepareBatch() constructs one OpenGLShader per filepath and runs
        // its CPU-only compile (ReadFile/PreProcess/shaderc/SPIRV-Cross/disk
        // cache) in parallel across shaders via ParallelFor — no GL call is
        // made until FinalizeBatch() below, so this may run on any thread.
        static TArray<Ref<Shader>> PrepareBatch(std::span<const FString> filepaths, std::atomic<u32>* progressCounter);

        // Issues the GL program creation/link for every CPU-prepared shader,
        // sequentially, on the calling thread — MUST be the render thread.
        // Entries where `alreadyFinal[i]` is true (pack-loaded, upstream of
        // PrepareBatch) pass through untouched.
        static TArray<Ref<Shader>> FinalizeBatch(TArray<Ref<Shader>> prepared, std::span<const bool> alreadyFinal);

      private:
        // Local build target for Reload. It never enters the name registry.
        OpenGLShader() : m_IsReloadCandidate(true) {}
        void AdoptLinkedProgram(OpenGLShader& candidate);
        void PublishProgram();

        // EnsureLinked from a use that cannot wait (Bind, or a raw program or
        // handle fetch), counted as a forced link (#1345). The constructors,
        // Reload and ShaderLibrary::FlushPendingShaders finish links on purpose
        // and call EnsureLinked directly, so they are not counted.
        void ForceLinkAtUse() const;

        // Tag type for the pack-data constructor (internal only)
        struct PackDataTag
        {
        };

        // Private constructor — creates a shader from pre-compiled SPIR-V (no file I/O or compilation)
        OpenGLShader(PackDataTag,
                     const std::string& name,
                     const std::string& filepath,
                     std::unordered_map<GLenum, TArray<u32>> vulkanSPIRV,
                     std::unordered_map<GLenum, TArray<u32>> openGLSPIRV);

        // Tag type for the CPU-prepare-only constructor used by PrepareBatch()
        // (internal only — see the class-level comment above).
        struct PrepareTag
        {
        };

        // Runs ONLY the CPU-side compile (PrepareCPU() below) — no GL calls,
        // m_CompilationStatus stays Pending until FinalizeGL() runs.
        OpenGLShader(PrepareTag, const std::string& filepath);

        // CPU-only compile: disk read, preprocessing, shaderc, SPIRV-Cross,
        // disk cache, reflection. No GL call — safe from any thread. Shared
        // by the ordinary synchronous constructor and PrepareBatch().
        void PrepareCPU();

        // GL program creation/link, using whatever PrepareCPU() computed.
        // MUST run on the render thread. Shared by the ordinary synchronous
        // constructor and FinalizeBatch().
        void FinalizeGL();

        static std::optional<std::string> ReadFile(const std::string& filepath);
        static std::string ProcessIncludesInternal(const std::string& source, const std::string& directory, std::unordered_set<std::string>& includedFiles, bool& missingInclude);

        // Static (touches no instance state, only the filesystem via
        // ProcessIncludes) so ComputeContentHash can call it without an
        // OpenGLShader to hang off — a source-only recompute of the same split
        // ordinary loading does.
        static std::unordered_map<GLenum, std::string> PreProcess(std::string_view source);

        // Returns false if any shader stage failed to compile (already logged via
        // OLO_CORE_CRITICAL). Callers must not proceed to link/finalize on failure —
        // set m_CompilationStatus to Failed and bail instead (see issue #568).
        [[nodiscard]] bool CompileOrGetVulkanBinaries(const std::unordered_map<GLenum, std::string>& shaderSources);
        [[nodiscard]] bool CompileOrGetOpenGLBinaries();
        void CreateProgram();

        /// Every graphics stage a program can carry: vertex, the two tessellation
        /// stages, geometry, fragment.
        static constexpr sizet kMaxGraphicsStages = 5;
        // The caller releases all attached stages in glShadersIDs, even on failure.
        [[nodiscard]] bool CompileGlslTextStages(GLenum const& program,
                                                 std::array<u32, kMaxGraphicsStages>& glShadersIDs) const;
        void CreateProgramFromGlslText();
        /// Whether this program takes the GLSL text route: OLO_GL_SHADERS_FROM_GLSL
        /// when set, the shader's own OLO_GL_GLSL_ROUTE token otherwise.
        [[nodiscard]] bool TakesGlslTextRoute() const;

        [[nodiscard]] bool Reflect(GLenum stage, const TArray<u32>& shaderData);

        // Helper to finalize a compiled shader program with registration, memory tracking, and SPIR-V decompilation
        void FinalizeProgram(GLenum const& program, const std::unordered_map<GLenum, TArray<u32>>& spirvMap);

        // Async link helpers — called after glLinkProgram() returns (non-blocking with extension)
        // The synchronous caller still has the cache key. Deferred callers
        // recompute it only after a successful link.
        void FinalizeAfterLink(const std::string& contentHash = {});

        // |contentHash| identifies the INPUT that produced this program (issue
        // #906) — the caller computes it once per route (m_OpenGLSPIRV for the
        // ordinary GL path via FinalizeAfterLink, m_VulkanSPIRV for
        // CreateProgramFromGlslText, the raw pre-patch GLSL text for
        // CreateProgramFromRawGLSL) and MUST pass the same value to both the
        // Load and the Save for one compile — the two must agree on what the
        // key represents, or a save writes a filename the next load never
        // looks for.
        void SaveProgramBinaryCache(const std::string& contentHash) const; // Extract & save program binary to disk cache

        // Loads the cached program binary into |program| (a freshly created, empty program
        // object) and verifies it links. Returns true only on a fresh, well-framed cache that
        // links cleanly; returns false — without asserting — on a missing/disabled cache, a
        // corrupt or truncated file, or a soft link failure, leaving the caller to recompile.
        // Shared by CreateProgram() and CreateProgramFromGlslText() so the on-disk framing is parsed
        // in exactly one place (see issue #267). No staleness check: |contentHash| already
        // identifies the exact input, so existence alone is validity (issue #906).
        [[nodiscard("Check the result — a false return means the caller must recompile")]] bool LoadProgramBinaryCache(GLenum program, const std::string& contentHash) const;

        // Which on-disk program-binary cache this shader's CURRENT variant owns.
        // The two variants must never share a file: the driver stamps the binary
        // with its own version, not with which GLSL branch produced it, so a
        // bindless binary loaded into a slot-based run would link cleanly and
        // sample nothing.
        [[nodiscard]] auto ProgramBinaryCacheSuffix() const -> std::string
        {
            return m_IsBindlessVariant ? ".cached_opengl.bindless.pgr" : ".cached_opengl.pgr";
        }

        // ---------------------------------------------------------------------
        // The heap-bindless compile route (issue #691).
        //
        // A shader written against include/BindlessHeap.glsl cannot travel the
        // normal path at ALL: tier 1 targets Vulkan SPIR-V and glslang rejects
        // GL_ARB_bindless_texture outright ("not allowed when using generating
        // SPIR-V codes" — pinned by BindlessShaderPipelineTest). So the bindless
        // variant is compiled from the ORIGINAL, include-resolved GLSL straight
        // through glShaderSource, skipping shaderc and SPIRV-Cross entirely.
        //
        // Two consequences a reader should expect rather than discover:
        //
        //   * NO SPIR-V, therefore no Reflect(). The five SPIR-V-reading shader
        //     tests still cover this file's SHARED declarations through the
        //     default variant (one source file, two builds), so what goes
        //     unvalidated is only the bindless branch's own declarations.
        //   * THE PROGRAM-BINARY CACHE MUST BE KEYED ON THE VARIANT. Loading a
        //     bindless binary into a slot-based run would be silently wrong, and
        //     the driver cannot tell them apart — same shader file, same driver
        //     stamp. This is the "encode the target env in the cache filename"
        //     lesson from ADR 0011 section 3, one variant axis over.
        // ---------------------------------------------------------------------

        // True when the source opts in (`OLO_BINDLESS` appears) AND the heap is
        // actually enabled. Checked once at compile time: flipping the runtime
        // toggle afterwards needs a shader reload to take effect.
        [[nodiscard]] static bool WantsBindlessVariant(const std::unordered_map<GLenum, std::string>& sources);

        // Compiles + links the bindless variant. Returns false on any failure,
        // and the caller then falls back to the ordinary path — a broken
        // bindless branch must cost the frame its optimisation, never its shader.
        [[nodiscard]] bool CreateProgramFromRawGLSL(const std::unordered_map<GLenum, std::string>& sources);

      private:
        u32 m_RendererID{};
        // PublishProgram syncs this identity only for a linked, live program.
        // A pending link or reload candidate owns its GL id privately.
        // RAII retires the entry, so a handle to a destroyed
        // object can never resolve to a recycled GL name (issue #691).
        RHI::ScopedResourceHandle m_RHIHandle;
        FString m_Name;
        FString m_FilePath;
        std::unordered_map<GLenum, TArray<u32>> m_VulkanSPIRV;
        std::unordered_map<GLenum, TArray<u32>> m_OpenGLSPIRV;

        std::unordered_map<GLenum, FString> m_OpenGLSourceCode;
        std::unordered_map<GLenum, FString> m_OriginalSourceCode; // Store original preprocessed source

        // True when this program was built by CreateProgramFromRawGLSL, i.e. it
        // indexes the descriptor heap rather than sampler binding points. Read
        // by the program-binary cache (which must not mix the two variants) and
        // exposed so a pass can assert it is not writing heap offsets at a
        // program that has no heap in it.
        bool m_IsBindlessVariant = false;
        // True when CreateProgramFromGlslText built the program (IsGlslTextRoute).
        bool m_IsGlslTextRoute = false;
        // True when this program declares u_MaterialHeapOffsets, i.e. reads its
        // MATERIAL textures from the material UBO rather than from sampler
        // bindings. NOT the same as m_IsBindlessVariant — see
        // Shader::ReadsMaterialHeapOffsets (issue #691).
        bool m_ReadsMaterialHeapOffsets = false;

        // Resource registry for automatic resource management
        ShaderResourceRegistry m_ResourceRegistry;

        // --- Async compilation state ---
        ShaderCompilationStatus m_CompilationStatus = ShaderCompilationStatus::Ready;
        f64 m_DeferredCompilationTime = 0.0;
        bool m_TrackedAllocation = false;
        const bool m_IsReloadCandidate = false;

        // Set during fragment-stage SPIR-V reflection when any declared
        // stage output matches the G-Buffer marker names. Drives
        // `IsDeferredCapable()`; see the base class declaration for the
        // marker set and rationale.
        bool m_IsDeferredCapable = false;

        // The uniform blocks this shader's SPIR-V declares, collected by
        // Reflect() and handed to the binding contract with every program
        // FinalizeProgram registers. The contract cannot get a block's name
        // from a program linked from SPIR-V (OpenGLBlockContract.h).
        TArray<OpenGLBlockContract::DeclaredBlock> m_ReflectedUniformBlocks;

        // Shader stage IDs kept alive until link completes (then detached/deleted)
        TArray<u32> m_PendingShaderIDs;

        // --- PrepareCPU() / FinalizeGL() split state (issue #907) ---
        // Set by PrepareCPU(); read by FinalizeGL() to reproduce the exact
        // branch the old single-phase constructor took, without redoing GL-
        // free work FinalizeGL() has no business repeating.
        bool m_WantsBindless = false; // WantsBindlessVariant(m_OriginalSourceCode) — decided in PrepareCPU() (no GL call), acted on in FinalizeGL()
        // The shader names OLO_GL_GLSL_ROUTE outside comments: it reaches the driver
        // as SPIRV-Cross GLSL text (CreateProgramFromGlslText), not glShaderBinary
        // SPIR-V. Decided in PrepareCPU() and on every reload; TakesGlslTextRoute()
        // folds in the A/B lever.
        bool m_WantsGlslRoute = false;
        bool m_VulkanCompileOk = false; // CompileOrGetVulkanBinaries() result (skipped when m_WantsBindless — see PrepareCPU())
        bool m_OpenGLCompileOk = false; // CompileOrGetOpenGLBinaries() result (same)

        // True only for a PrepareTag-constructed shader (i.e. running inside
        // PrepareBatch()'s outer ParallelFor across shaders). CompileOrGet*
        // Binaries() each run their own inner ParallelFor over a shader's 1-2
        // stages, which is the right call when it is the ONLY parallelism
        // (the ordinary single-shader constructor) but becomes 52 outer tasks
        // each launching more nested tasks for 1-2 items when it is NOT — pure
        // scheduling overhead with no work left to parallelize into, measured
        // to cost most of the batch's would-be speedup. Read by CompileOrGet*
        // Binaries() to force their inner ParallelFor single-threaded in that
        // case, so the only parallelism is the outer one (issue #907).
        bool m_SkipNestedParallelism = false;
        // Starts timing at the same point the old constructor's local `const
        // Timer timer;` did (after registration/logging, before compile) —
        // see PrepareCPU()/FinalizeGL(). Kept as a member so total elapsed
        // time still covers both phases, wherever/whenever FinalizeGL() runs.
        Timer m_CompileTimer;
    };

} // namespace OloEngine
