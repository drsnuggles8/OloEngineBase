#pragma once

// VulkanPipelinePrecache: collects complete PSO requests from content and the
// selected rendering configuration, and prepares them off the draw threads
// within a per-frame budget (issue #1345). VulkanPipelineBuilder owns the
// pipelines, the request ledger and the creation itself; this class decides
// WHAT to request and WHEN, and says whether a shader is render-ready.
//
// WHERE REQUESTS COME FROM
//   Content: every VulkanShader / VulkanComputeShader reports itself here when
//     its modules exist (construction, hot reload) and when it dies. A shader
//     comes into existence when content needs it — a library load, a pass's
//     Init(), a material asset naming a custom shader, a shader graph, a
//     streamed region's assets — so this is the content hook, and it needs
//     nothing from the streaming system (#434) to work.
//   Configuration: the renderer publishes a configuration tag (path, G-Buffer
//     sample count, upscale mode, OIT; MakePipelineConfigurationTag) whenever
//     its frame graph declaration changes.
//   The complete key: the PipelineManifest, recorded from the draws that had to
//     create pipelines, says which (formats, samples, patch size) each shader
//     identity has needed under which configuration. A live shader is requested
//     against every entry: the selected configuration's entries first, other
//     configurations' after them (speculatively, so an MSAA or path switch the
//     project has made before finds its pipelines ready).
//
// WHEN WORK RUNS
//   Requests are made on the thread that reports the shader (it snapshots the
//   modules). Creation runs on dedicated worker threads, never inside a
//   recording region. Tick() runs once per frame on the render thread, outside
//   recording, and hands the workers that frame's budget (JobsPerFrame starts);
//   whatever exceeds it waits for the next frame. While no frame comes (loading)
//   the workers refill the same budget every 33 ms themselves. Nothing ever
//   blocks on the queue: a draw that arrives first creates its own pipeline and
//   is counted as requested too late.
//
// READINESS
//   A tracked shader is RENDER-READY when every request it has for the selected
//   configuration is created. The claim goes to the builder's ledger, so a draw
//   that then needs a pipeline nobody requested for that shader is counted as a
//   ReadyClaimViolation and logged, instead of hiding behind the claim. A shader
//   the manifest does not know yet is reported UNKNOWN, never ready: its first
//   draw is a counted never-requested miss, recorded so the next session
//   requests it.
//
// Locking: m_Mutex guards everything below; it is taken BEFORE the builder's
// lock (requests), never while holding it (the builder records draw creations
// after releasing its own).

#include "OloEngine/Core/Base.h"

#if OLO_WITH_VULKAN

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Renderer/PipelineDrawDeclaration.h"
#include "OloEngine/Renderer/PipelineManifest.h"
#include "OloEngine/Renderer/PipelineReadiness.h"
#include "Platform/Vulkan/VulkanPipelineBuilder.h"

#include <atomic>
#include <condition_variable>
#include <optional>
#include <span>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <array>
#include <chrono>
#include <unordered_map>

namespace OloEngine
{
    class VulkanComputeShader;
    class VulkanShader;

    // A key a draw created or refreshed, waiting to be merged into the manifest.
    struct VulkanPipelinePrecacheRecord
    {
        FString Shader;
        u32 StageMask = 0;
        PipelineSignature Signature;
        FString Tag;
    };

    template<>
    struct TIsTriviallyRelocatable<VulkanPipelinePrecacheRecord>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(VulkanPipelinePrecacheRecord::Shader)> &&
                                      TIsTriviallyRelocatable_V<decltype(VulkanPipelinePrecacheRecord::StageMask)> &&
                                      TIsTriviallyRelocatable_V<decltype(VulkanPipelinePrecacheRecord::Signature)> &&
                                      TIsTriviallyRelocatable_V<decltype(VulkanPipelinePrecacheRecord::Tag)>;
    };

    class VulkanPipelinePrecache
    {
      public:
        [[nodiscard]] static VulkanPipelinePrecache& Get();

        struct StartOptions
        {
            bool LoadAndSaveManifest = true; ///< Read the shipped seed + machine manifest, save at Stop().
            bool StartWorkers = true;        ///< False: requests are prepared only by PrepareQueued (tests).
        };

        // Device bring-up / teardown (VulkanContext). Stop() joins the workers
        // and saves the manifest; it must run before the builder's ReleaseAll.
        void Start(const StartOptions& options);
        void Stop();
        [[nodiscard]] bool IsStarted() const;

        // --- Content -----------------------------------------------------------
        void OnShaderReady(VulkanShader& shader);
        void OnShaderReloaded(VulkanShader& shader, const TArray<VulkanPipelineBuilder::Key>& invalidated);
        void OnShaderDestroyed(const VulkanShader& shader);
        void OnComputeShaderReady(VulkanComputeShader& shader);
        void OnComputeShaderReloaded(VulkanComputeShader& shader, const TArray<VulkanPipelineBuilder::Key>& invalidated);
        void OnComputeShaderDestroyed(const VulkanComputeShader& shader);

        // --- Configuration -----------------------------------------------------
        // The renderer publishes its tag every frame graph compile. The
        // SELECTED configuration is every tag published within the last
        // kTagWindowFrames frames that published any: one tag normally, two
        // when a viewport and a preview with different settings render (even
        // on alternate frames). A switch adds the new tag at the next Tick and
        // drops the old one once it has not been drawn for the window; frames
        // that compile no frame graph change nothing. A draw creation is
        // recorded under the tag published last, which is its own renderer's:
        // each renderer's CompileFrameGraph is followed by its own Execute.
        void SetConfigurationTag(std::string_view tag);
        [[nodiscard]] std::string GetConfigurationTag() const;
        static constexpr u64 kTagWindowFrames = 8;

        // --- Pass declarations (issue #1669) -------------------------------------
        // A render pipeline's declared draws, as its compiled frame graph
        // lists them: every (shader, targets) a reachable pass draws, and every
        // (lane, targets) it replays content into. `source` identifies the
        // publisher (one render pipeline per view); `hash` is
        // HashDrawDeclarations(draws). Called every frame: an unchanged hash
        // costs one lookup. A changed set is requested at once, on the calling
        // thread, ahead of the frame that draws under it:
        //   - a pass-owned shader against its declared targets;
        //   - every shader content has submitted to a lane (NoteContentShader)
        //     against each of that lane's declared targets.
        // These requests need no manifest: a first session on a machine, a
        // configuration nobody selected before and a material new to the
        // project are requested the same way.
        void PublishDeclaredDraws(u64 source, std::span<const PipelineDrawDeclaration> draws, u64 hash);
        void RetireDeclaredDraws(u64 source);

        // Content submitted a draw of `shader` to these lanes (any thread).
        // Requests the shader against every declared target of each lane, at
        // urgent priority: its draw is in this frame. `patchControlPoints` is
        // the patch size the draw records (0 without tessellation).
        void NoteContentShader(DrawContentLane lanes, RHI::ResourceHandle shader, u32 patchControlPoints);
        // Changes whenever the precache forgets what content it was told about
        // (Start, Stop, a cold restart), so a caller's own "already noted"
        // cache knows to tell it again. Never 0.
        [[nodiscard]] u64 GetContentEpoch() const
        {
            return m_ContentEpoch.load(std::memory_order_relaxed);
        }

        // Issue #1651. Whether every pipeline `shader` needs in the lanes it
        // was noted in is created: Ready, Compiling (requested, not created
        // yet) or Unknown (the shader was never noted, or no lane it is in has
        // declared targets: its draw creates synchronously and is counted).
        [[nodiscard]] PipelineContentState GetContentState(RHI::ResourceHandle shader);
        // The same for the pass-owned shaders declared as drawn FOR this kind
        // of mesh content (shadow casters, the depth prepass): Ready when all
        // are created, or when none is declared.
        [[nodiscard]] PipelineContentState GetDeclaredContentState(DrawContentKind kinds);

        // The swapchain format, once the API knows it: a draw declared into
        // the backbuffer cannot be requested before.
        void SetBackbufferFormat(VkFormat format);

        // The builder created `signature` for `shader` on a draw thread.
        void RecordDrawCreation(std::string_view shader, u32 stageMask, const PipelineSignature& signature);

        // Once per frame, render thread, outside every recording region.
        void Tick();

        // Prepare up to `maxJobs` queued requests on the calling thread; what the
        // workers do, made deterministic for tests. Returns how many ran.
        sizet PrepareQueued(sizet maxJobs);

        // Fill the Vulkan half of a readiness snapshot (re-evaluates readiness).
        void FillSnapshot(PipelineReadinessSnapshot& snapshot);
        void ResetCounters();

        // Write the manifest now if this session persists it and it changed
        // (Stop() does the same). Build Game calls it before staging the file,
        // so a packaged runtime gets this session's records too.
        void SaveManifest();

        // The manifest, for tests and for the game build's staging step.
        [[nodiscard]] PipelineManifest CopyManifest();
        void SetManifestForTesting(PipelineManifest manifest);
        // A first session inside a running process (#1650): drop every created
        // pipeline and request, reset the request counters, replace the
        // manifest with `manifest` and request every live shader from it, as a
        // new process would at start-up. Returns the new session, which every
        // key drawn from now on is stamped with (PipelineManifest::SeenInSession).
        u64 RestartColdForTesting(PipelineManifest manifest);
        // While held, neither Tick nor the loading refill grants the workers a
        // budget, so a queued request stays queued until PrepareQueued (or the
        // draw that needs it) creates it. For a test that has to observe the
        // frames in which a pipeline is still compiling (#1651): with workers
        // running, how many such frames there are depends on the machine.
        void HoldWorkersForTesting(bool hold);

        static constexpr u32 kDefaultJobsPerFrame = 4;
        static constexpr u32 kDefaultWorkers = 2;
        static constexpr sizet kMaxPendingShadersReported = 32;

      private:
        VulkanPipelinePrecache() = default;

        // A key requested because a declaration asked for it.
        struct DeclaredKey
        {
            VulkanPipelineBuilder::Key PipelineKey;
            DrawContentKind Content = DrawContentKind::None; ///< A pass-owned shader drawn for this mesh content.
            bool FromLane = false;                           ///< Requested for content the shader was submitted as.
        };

        struct Tracked
        {
            FString Name;
            u32 StageMask = 0;
            u64 ShaderKey = 0;
            bool Compute = false;
            bool HasSelectedEntries = false;
            bool DeclaredReady = false;
            TArray<VulkanPipelineBuilder::Key> SelectedKeys; ///< From the manifest, selected configuration.
            TArray<DeclaredKey> DeclaredKeys;                ///< From pass declarations and noted content (#1669).
            // GetContentState's answer while it is Ready: valid for the
            // declaration generation it was computed in (a created pipeline
            // stays created until its shader is invalidated, which resets this).
            u64 LaneKeysReadyGeneration = 0;
        };

        // Content noted for one shader (NoteContentShader).
        struct ContentShader
        {
            DrawContentLane Lanes = DrawContentLane::None;
            u32 PatchControlPoints = 0;
        };

        // A published declaration, WITHOUT the publisher's Ref<Shader>: the
        // program is kept as an identity to compare a live shader against and
        // is never dereferenced. Holding the Ref here would run a shader's
        // destructor under m_Mutex when a set is replaced, and that destructor
        // calls OnShaderDestroyed, which takes m_Mutex.
        struct DeclaredDraw
        {
            const Shader* Program = nullptr;
            DrawContentLane Lane = DrawContentLane::None;
            DrawContentKind Content = DrawContentKind::None;
            DrawTargetSignature Targets;
            u32 PatchControlPoints = 0;
        };

        struct DeclaredSource
        {
            TArray<DeclaredDraw> Draws;
            u64 Hash = 0;
            // Draws that name a texture by handle whose image is not live
            // (yet): they request nothing, and an unchanged set is not looked
            // at again, so they are counted here and retried.
            u32 Unresolved = 0;
            u32 PublishesSinceRetry = 0;
        };
        static constexpr u32 kUnresolvedRetryPublishes = 30;
        // Lock held. How many of a source's draws name a texture by handle
        // that cannot be resolved now.
        [[nodiscard]] u32 CountUnresolvedLocked(const DeclaredSource& declared) const;

        // Lock held. Requests every manifest entry for one tracked shader.
        void RequestFromManifest(Tracked& tracked, VulkanShader* graphics, VulkanComputeShader* compute);
        // Lock held. Requests every declared draw that names this shader, and
        // every lane target for a shader content submitted (#1669).
        void RequestFromDeclarations(Tracked& tracked, VulkanShader& shader);
        // Lock held. RequestFromDeclarations for every tracked graphics shader:
        // after a publication, a retirement or a backbuffer format change.
        void RequestAllDeclarationsLocked();
        // Lock held. The backend targets a declared signature names, or
        // nullopt when they cannot be named yet (the backbuffer before its
        // format is known, a depth texture that is not live).
        [[nodiscard]] std::optional<VulkanRenderTargetDesc> ResolveTargetsLocked(const DrawTargetSignature& signature,
                                                                                 VkFormat backbufferFormat) const;
        // Lock held. The tracked shader a handle names, or null.
        [[nodiscard]] VulkanShader* FindTrackedShaderLocked(RHI::ResourceHandle shader) const;
        // Lock held. Ready / Compiling over a set of declared keys; `any` is
        // set when at least one key passed the filter.
        template<typename Filter>
        [[nodiscard]] PipelineContentState StateOfDeclaredKeysLocked(const Tracked& tracked, Filter&& filter, bool& any) const;
        void RequestAllLocked();
        void EvaluateReadinessLocked(bool force);
        void ApplySelectedTagsLocked(TArray<FString> tags);
        void RevokeReadyClaimsLocked();
        // Lock held. The configuration selection of a new session (the empty
        // tag) and no pending records: Start and RestartColdForTesting.
        void ResetSelectionLocked();
        [[nodiscard]] bool IsSelectedLocked(std::string_view tag) const;
        [[nodiscard]] bool ClaimsAllowedLocked() const;
        [[nodiscard]] FString JoinSelectedTagsLocked() const;
        void DrainPendingRecordsLocked();
        // Lock held. False when this device cannot create the signature (a
        // manifest recorded on another GPU or a packaged seed): an attachment
        // format without the attachment feature, a sample count or colour
        // count over the device limits, a patch over maxTessellationPatchSize.
        // Each unsupported signature is logged once per device and counted.
        [[nodiscard]] bool IsSupportedOnDeviceLocked(const PipelineSignature& signature);
        void SaveManifestLocked();
        void WorkerLoop();
        void StopWorkers();

        mutable std::mutex m_Mutex;
        bool m_Started = false;
        bool m_Persist = false;
        PipelineManifest m_Manifest;
        TArray<FString> m_SelectedTags;                     ///< Sorted: what requests are prioritised and judged by.
        FString m_PublishedTag;                             ///< The tag published last.
        TArray<FString> m_FrameTags;                        ///< Tags published since the last Tick.
        TArray<FString> m_LastFrameTags;                    ///< The last publishing frame's tags (sorted).
        u64 m_PublishFrame = 0;                             ///< Counts frames that published a tag.
        std::unordered_map<std::string, u64> m_TagLastSeen; ///< Tag -> the publishing frame it was last drawn in.

        // Draw records arrive from recording threads; they take only this
        // small lock and are merged into the manifest under m_Mutex at Tick,
        // so a hit's manifest refresh never waits for readiness or a save.
        std::mutex m_RecordMutex;
        bool m_Recording = false; ///< Records are kept only while started (guarded by m_RecordMutex).
        FString m_RecordTag;      ///< m_PublishedTag, as the recording threads see it.
        TArray<VulkanPipelinePrecacheRecord> m_PendingRecords;
        std::unordered_map<const VulkanShader*, Tracked> m_Graphics;
        std::unordered_map<const VulkanComputeShader*, Tracked> m_Compute;

        // Pass declarations (#1669).
        std::unordered_map<u64, DeclaredSource> m_DeclaredSources;        ///< Publisher -> its declared draws.
        std::unordered_map<const VulkanShader*, ContentShader> m_Content; ///< Shaders content submitted, by lane.
        u64 m_DeclarationGeneration = 1;                                  ///< Bumps whenever the declared keys can have changed.
        std::atomic<u64> m_ContentEpoch{ 1 };
        // Every format a frame's backbuffer has had. More than one in a
        // session is normal: under HDR output the frame graph draws into a
        // composition image and the display encode into the swapchain image,
        // each "the backbuffer" for its part of the frame, in different formats.
        static constexpr u32 kMaxBackbufferFormats = 6;
        std::array<VkFormat, kMaxBackbufferFormats> m_BackbufferFormats{};
        u32 m_BackbufferFormatCount = 0;
        // GetDeclaredContentState's last answer per kind mask (index = the mask).
        struct KindState
        {
            u64 Generation = 0;
            u64 Completions = ~0ull;
            PipelineContentState State = PipelineContentState::Ready;
        };
        std::array<KindState, 4> m_KindStates{};
        u64 m_EvaluatedCompletions = ~0ull;
        bool m_ReadinessDirty = true;
        PipelineReadinessSnapshot m_LastReadiness;
        u32 m_JobsPerFrame = kDefaultJobsPerFrame;
        std::unordered_map<std::string, bool> m_SignatureSupport; ///< Per device: cleared at Start.
        u32 m_UnsupportedSignatures = 0;

        // Workers: Tick() grants m_Tokens; each started creation spends one.
        std::mutex m_WorkMutex;
        std::condition_variable m_WorkCv;
        u32 m_Tokens = 0;
        bool m_HoldWorkers = false;                              ///< HoldWorkersForTesting (guarded by m_WorkMutex).
        std::chrono::steady_clock::time_point m_LastFrameTick{}; ///< The last Tick (a real frame).
        std::chrono::steady_clock::time_point m_LastGrant{};     ///< The last budget grant, Tick or refill.
        // With no frame for kNoFrameThreshold the process is loading, and the
        // workers grant themselves the per-frame budget every
        // kLoadingRefillInterval (see WorkerLoop). A slow frame (under 4 fps)
        // is not loading; the per-frame bound holds for it.
        static constexpr std::chrono::milliseconds kNoFrameThreshold{ 250 };
        static constexpr std::chrono::milliseconds kLoadingRefillInterval{ 33 };
        bool m_StopRequested = false;
        static constexpr u32 kMaxWorkers = 8;
        std::array<std::thread, kMaxWorkers> m_Workers;
        u32 m_WorkerCount = 0;
    };
} // namespace OloEngine

#endif // OLO_WITH_VULKAN
