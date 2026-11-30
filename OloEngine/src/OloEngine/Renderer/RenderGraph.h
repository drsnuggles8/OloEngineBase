#pragma once

#include "OloEngine/Containers/LinkedList.h"
#include "OloEngine/Containers/String.h"

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/FrameBlackboard.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/MemoryBarrierFlags.h"
#include "OloEngine/Renderer/RGBuilder.h"
#include "OloEngine/Renderer/RenderGraphOutOfBand.h"
#include "OloEngine/Renderer/RendererAPI.h"
#include "OloEngine/Renderer/TemporalHistoryRegistry.h"
#include "OloEngine/Renderer/Debug/RendererMemoryReport.h"
#include "OloEngine/Renderer/TransientPool.h"
#include "OloEngine/Renderer/RenderGraphNode.h"
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <vector>
#include <unordered_map>
#include <string>
#include <string_view>
#include <unordered_set>
#include <glm/glm.hpp>

namespace OloEngine
{
    namespace RenderGraphHazardValidator
    {
        struct PhysicalAccess;
    }

    // Lightweight string-interner used by RenderGraph to convert resource and
    // pass names into stable u32 IDs. Hot-path maps store IDs as keys so
    // lookups avoid the per-call string hashing + comparison cost that
    // dominates MSVC Debug profiles of `PopulateBlackboard`.
    //
    // Two instances live on RenderGraph: `m_ResourceNames` (texture /
    // framebuffer / buffer / view names) and `m_PassNames` (pass / node
    // names). Keep them separate so resource and pass IDs do not collide in
    // any shared map (none today, but the contract is enforced by
    // construction).
    //
    // ID 0 is reserved as the invalid sentinel; the first real interned ID
    // is 1. `Intern` adds; `Find` is read-only.
    class RGStringInterner
    {
      public:
        // Returns a stable u32 ID for `name`. Same name -> same ID across
        // the lifetime of the interner. Empty names return 0.
        u32 Intern(std::string_view name)
        {
            if (name.empty())
                return 0u;
            if (const auto it = m_IDByName.find(name); it != m_IDByName.end())
                return it->second;
            const auto id = static_cast<u32>(static_cast<sizet>(m_NameByID.Num()));
            m_NameByID.Emplace(name);
            // The std map retains its own key; the indexed names use UE ownership.
            m_IDByName.emplace(m_NameByID.Last().ToStdString(), id);
            return id;
        }

        [[nodiscard]] u32 Find(std::string_view name) const
        {
            if (name.empty())
                return 0u;
            if (const auto it = m_IDByName.find(name); it != m_IDByName.end())
                return it->second;
            return 0u;
        }

        // Return an owning snapshot so it remains valid after Clear or reuse.
        [[nodiscard]] FString NameOf(u32 id) const
        {
            if (id == 0u || id >= static_cast<sizet>(m_NameByID.Num()))
                return {};
            return m_NameByID[id];
        }

        [[nodiscard]] sizet Size() const
        {
            // Index 0 is reserved as the invalid sentinel.
            return m_NameByID.IsEmpty() ? 0u : (static_cast<sizet>(m_NameByID.Num()) - 1u);
        }

        void Clear()
        {
            m_IDByName.clear();
            m_NameByID.Reset();
            // Reserve slot 0 as the invalid sentinel.
            m_NameByID.Emplace();
        }

        RGStringInterner()
        {
            // Reserve slot 0 as the invalid sentinel so a default-constructed
            // ID always means "unknown".
            m_NameByID.Emplace();
        }

      private:
        RGTransparentStringMap<u32> m_IDByName;
        TArray64<FString> m_NameByID; // index 0 unused (invalid sentinel)
    };

    // @brief Manages a graph of render nodes forming a complete rendering pipeline.
    class RenderGraph : public RefCounted
    {
      public:
        RenderGraph() = default;
        // Detaches its out-of-band ledger from RGOutOfBand if it is the
        // active one, so no access site records into a freed ledger.
        ~RenderGraph();

        friend class RGBuilder;

        void Init(u32 width, u32 height);
        void Shutdown();

        // -------------------------------------------------------------------
        // Dynamic Resolution Scaling
        // -------------------------------------------------------------------
        // Set the render scale applied to the current physical dimensions.
        // Scale is clamped to [0.25, 1.0]. Calls ApplyRenderViewport() on all
        // registered passes WITHOUT reallocating any GPU resources — only the
        // glViewport dimensions change. The physical FBO size is unchanged.
        // At scale 1.0 the DRS override is cleared (viewport == physical size).
        void SetRenderScale(f32 scale);

        // Return the render viewport dimensions (physical size * render scale).
        [[nodiscard]] u32 GetRenderWidth() const;
        [[nodiscard]] u32 GetRenderHeight() const;

        // Return the current render scale [0.25, 1.0].
        [[nodiscard]] f32 GetRenderScale() const
        {
            return m_RenderScale;
        }

        // An upscale preset owns the internal scale: it renders the scene band
        // at its own reduced size, and a dynamic scale on top would hand the
        // scene-band passes display-relative bounds. While one is active the
        // pipeline HOLDS the dynamic scale at 1.0 (no corner viewport, bounds
        // (1, 1)) and warns; the requested scale is kept and returns when the
        // preset is Off. The benchmark manifest refuses the combination.
        void SetRenderScaleHeld(bool held);
        [[nodiscard]] bool IsRenderScaleHeld() const
        {
            return m_RenderScaleHeld;
        }
        // The scale in force: GetRenderScale(), or 1.0 while held. Render
        // width, height and bounds all follow it.
        [[nodiscard]] f32 GetEffectiveRenderScale() const
        {
            return m_RenderScaleHeld ? 1.0f : m_RenderScale;
        }

        // Physical (display) framebuffer size from the last Resize(). This is the
        // full output resolution, independent of any FSR1 reduced-size scene band,
        // so callers can size the display-res post chain / EASU output correctly.
        [[nodiscard]] u32 GetPhysicalWidth() const
        {
            return m_PhysicalWidth;
        }
        [[nodiscard]] u32 GetPhysicalHeight() const
        {
            return m_PhysicalHeight;
        }

        // Return (renderWidth / physicalWidth, renderHeight / physicalHeight).
        // Shaders can use this to clamp UV coordinates so screen-space passes
        // that read from a DRS-scaled buffer don't sample uninitialized texels.
        [[nodiscard]] glm::vec2 GetRenderScaleBounds() const;

        // Clear all topology bookkeeping (passes, nodes, edges, cached
        // execution order/plans) WITHOUT touching
        // the graph entry objects themselves.
        // Used by `Renderer3D::ConfigureRenderGraph(RenderingPath)` to rebuild
        // the graph when the user switches between Forward / Forward+ /
        // Deferred at runtime. Because graph entries are owned externally as
        // `Ref<>`s on `Renderer3D::s_Data`, their framebuffers and internal
        // state survive the reset. Callers must re-`AddNode` every
        // graph entry they want in the new topology and re-issue all edges
        // before calling `SetFinalPass` / `ValidateResourceHazards` again.
        void ResetTopology();

        void AddNode(const Ref<RenderGraphNode>& node);
        // Connect two graph entries: establishes execution ordering.
        void ConnectPass(const std::string& outputPass, const std::string& inputPass);

        // Add an execution-ordering dependency without framebuffer piping.
        // Use this when the upstream pass produces outputs consumed via texture bindings
        // rather than framebuffer attachments (e.g., shadow maps).
        void AddExecutionDependency(const std::string& beforePass, const std::string& afterPass, bool persistent = true);

        // Execute all passes in the correct order
        void Execute();

        // Resize all passes in the graph
        void Resize(u32 width, u32 height);

        // Set the final pass in the graph
        void SetFinalPass(const std::string& passName);

        template<typename T>
        Ref<T> GetNode(std::string_view name)
        {
            if (const auto it = m_NodeLookup.find(name); it != m_NodeLookup.end())
            {
                return it->second.As<T>();
            }
            return nullptr;
        }

        template<typename T>
        Ref<T> GetNode(std::string_view name) const
        {
            if (const auto it = m_NodeLookup.find(name); it != m_NodeLookup.end())
            {
                return it->second.As<T>();
            }
            return nullptr;
        }

        [[nodiscard]] bool IsFinalPass(std::string_view passName) const;
        [[nodiscard]] const FString& GetFinalPassName() const
        {
            return m_FinalPassName;
        }

        struct ConnectionInfo
        {
            FString OutputPass;
            FString InputPass;
            u32 AttachmentIndex = 0;
        };

        [[nodiscard]] TArray64<ConnectionInfo> GetConnections() const;

        struct NodeSubmissionInfo
        {
            FString NodeName;
            bool DeclaresResources = false;
            RenderGraphPassWorkType WorkType = RenderGraphPassWorkType::Graphics; // Scheduler metadata
            bool AsyncComputeCandidate = false;                                   // Scheduler metadata
        };
        [[nodiscard]] TArray64<NodeSubmissionInfo> GetNodeSubmissionInfo() const;

        // @brief Get the topologically-sorted node execution order (for testing/inspection).
        [[nodiscard]] std::span<const FString> GetExecutionOrder() const
        {
            return { m_ExecutionOrder.GetData(), static_cast<sizet>(m_ExecutionOrder.Num()) };
        }

        // Validates only the dependency topology/cycle state without
        // inspecting resource declarations. Use this before frame
        // compilation when the caller needs a cycle-free graph but compiled
        // resource validation will happen later from authoritative
        // RGBuilder-produced accesses.
        [[nodiscard]] bool ValidateExecutionTopology();

        // -------------------------------------------------------------------
        // Resource-aware hazard validation
        // -------------------------------------------------------------------
        // Validates resource hazards using the best declaration source
        // currently available:
        //  - before BuildFrameGraph(), it uses legacy DeclareRead/DeclareWrite
        //    metadata for topology-time validation;
        //  - after BuildFrameGraph() has produced dynamic RGBuilder accesses,
        //    it automatically switches to compiled-frame validation using the
        //    current frame's declarations and culling state.
        // This catches missing `ConnectPass` / `AddExecutionDependency` calls
        // during topology composition while still making built frames validate
        // against setup-authoritative resource contracts.
        // Production runtime code should treat pre-build results as
        // diagnostics only; authoritative correctness comes from
        // ValidateCompiledResourceHazards() after BuildFrameGraph().
        //
        // Call this AFTER all passes are added and connections made — the
        // first call forces topological sort if needed. Returns the list of
        // hazards (empty vector = clean). Also logs each hazard as an error
        // through the engine logger.
        enum class HazardKind
        {
            ReadAfterWrite,                 // reader does not depend on writer
            WriteAfterWrite,                // later writer does not depend on previous writer
            WriteAfterRead,                 // later writer does not depend on prior reader
            ResourceKindMismatch,           // same logical resource declared with conflicting kinds
            FeedbackWithoutDeclaration,     // same pass reads+writes overlapping subresource
            ImportedResourceLifetimeMisuse, // imported resource is used without valid backing
            Cycle,                          // dependency graph has a cycle; hazards could not be validated
            // Out-of-band boundaries (issue #1331, RenderGraphOutOfBand.h):
            OutOfBandOrdering,             // declared accesses ordered against their contract
            UndeclaredOutOfBandAccess,     // the ledger saw an access no declaration covers
            UnregisteredOutOfBandBoundary, // a declaration or access names no registered boundary
        };
        struct Hazard
        {
            HazardKind Kind;
            FString Resource;
            FString Producer; // writer (RAW / WAW) or reader (WAR)
            FString Consumer; // reader (RAW), later writer (WAW / WAR)
            FString Message;
        };
        [[nodiscard]] TArray64<Hazard> ValidateResourceHazards();

        // Validates the compiled frame after BuildFrameGraph() using the
        // current frame's dynamic RGBuilder declarations and culling state.
        // This is the authoritative per-frame validation path for graph-native
        // nodes whose setup contract can legitimately declare zero accesses
        // when disabled.
        [[nodiscard]] TArray64<Hazard> ValidateCompiledResourceHazards();

        struct ResourceInfo
        {
            FString Name;
            RGResourceDesc Desc;
            bool HasExternalBacking = false;
            RGTextureHandle TextureHandle;
            RGBufferHandle BufferHandle;
            RGFramebufferHandle FramebufferHandle;
            TArray64<FString> Producers;
            TArray64<FString> Consumers;
        };

        void ImportResource(std::string_view name, const RGResourceDesc& desc);
        void ClearImportedResources();
        [[nodiscard]] std::span<const ResourceInfo> GetRegisteredResources() const;
        [[nodiscard]] const ResourceInfo* FindRegisteredResource(std::string_view name) const;
        // Base-name lookups return the latest explicit version when one exists
        // (for example "SceneColor" -> "SceneColor@PassB"). Exact
        // versioned names still resolve verbatim. Falls through to the
        // base-name alias table (see RegisterTextureAlias / RegisterFramebufferAlias)
        // when the name itself is not registered — used for dynamic-chain
        // names like "PostProcessColor" that point at whichever upstream
        // pass produced the latest output for the active configuration.
        [[nodiscard]] RGTextureHandle GetTextureHandle(std::string_view name) const;
        [[nodiscard]] RGBufferHandle GetBufferHandle(std::string_view name) const;
        [[nodiscard]] RGFramebufferHandle GetFramebufferHandle(std::string_view name) const;

        // -------------------------------------------------------------------
        // Base-name aliases
        // -------------------------------------------------------------------
        // Register `aliasName` as a synonym for `targetBaseName` so
        // GetTextureHandle / GetFramebufferHandle queries against the alias
        // resolve through to the latest versioned producer of the target.
        // Intended for "logical chain endpoints" — e.g.
        // `RegisterFramebufferAlias("PostProcessColor", "AOApplyColor")` so
        // downstream post-process passes that read by the abstract name
        // `PostProcessColor` get the AOApply output without hard-coding
        // every possible upstream. Pipeline code re-registers each frame
        // (PopulateBlackboard) based on which upstream is active.
        // Cleared by ClearImportedResources().
        void RegisterTextureAlias(std::string_view aliasName, std::string_view targetBaseName);
        void RegisterFramebufferAlias(std::string_view aliasName, std::string_view targetBaseName);

        // Debug accessors: read-only views into the alias and latest-version
        // tables. Used by the Render Graph Debugger to surface what
        // GetTextureHandle / GetFramebufferHandle would resolve to without
        // mutating state. Not for runtime use.
        // Resolved alias snapshots for the debugger. Built on demand from
        // the id-keyed internal maps so the storage layout can stay packed
        // without forcing the debugger to learn about interned IDs.
        [[nodiscard]] std::map<std::string, std::string> GetTextureBaseNameAliases() const;
        [[nodiscard]] std::map<std::string, std::string> GetFramebufferBaseNameAliases() const;
        [[nodiscard]] const RGTransparentStringMap<RGTextureHandle>& GetLatestTextureHandlesByBaseName() const
        {
            return m_LatestTextureHandlesByBaseName;
        }
        [[nodiscard]] const RGTransparentStringMap<RGFramebufferHandle>& GetLatestFramebufferHandlesByBaseName() const
        {
            return m_LatestFramebufferHandlesByBaseName;
        }

        // Reverse-lookup: given a handle returned by ImportTexture /
        // CreateFramebufferAttachmentView / WriteNewVersion, find the
        // canonical registered name. Returns the first matching ResourceInfo
        // name, or an empty string if no registered resource owns this
        // handle. O(N) over registered resources — debug-only.
        [[nodiscard]] FString ReverseResolveTextureName(RGTextureHandle handle) const;
        [[nodiscard]] FString ReverseResolveFramebufferName(RGFramebufferHandle handle) const;

        // If `name` is a texture view created via CreateFramebufferAttachmentView,
        // returns the parent framebuffer's registered resource name. Empty
        // string when the name is not a known attachment view. Used by the
        // RGBuilder to propagate texture-view reads to the parent framebuffer's
        // lifetime so the transient planner doesn't alias a parent framebuffer
        // with a downstream pass that's still reading one of its attachments.
        [[nodiscard]] FString FindAttachmentViewParent(std::string_view name) const;

        // What a physical texture IS in this frame's graph, for the copy ledger
        // (issue #1332). Several names can answer to one object -- attachment
        // views of one attachment, transients sharing an alias slot -- so the
        // issuing pass's own declarations are searched first: a destination
        // matches a declared write, a source a declared read and then any
        // declared access. Failing those, any texture name, then any
        // framebuffer attachment ("SceneColor[3]", "SceneColor[depth]"); a
        // texture the graph does not know is "<external>". Debug-only: walks
        // every registered name.
        struct CopyOperandDescription
        {
            FString Name;
            bool DeclaredByPass = false;
            std::optional<u32> BytesPerTexel;
            u32 Samples = 1;
        };
        [[nodiscard]] CopyOperandDescription DescribeCopyOperand(RHI::ResourceHandle texture, std::string_view passName,
                                                                 bool asDestination) const;
        // The same for one attachment of a framebuffer a blit names by its RHI
        // handle: `colorAttachment` empty means the depth attachment. Declared
        // when the pass wrote the framebuffer or any attachment view of it.
        [[nodiscard]] CopyOperandDescription DescribeBlitOperand(RHI::ResourceHandle framebuffer,
                                                                 std::optional<u32> colorAttachment,
                                                                 std::string_view passName, bool asDestination) const;

        // The access declarations a pass made in the last BuildFrameGraph, with
        // attachment views spelled out (a framebuffer write lists a write of
        // each of its views), or null for a pass that declared nothing. Debug
        // and test introspection: the export-freshness check of #1332 walks it.
        [[nodiscard]] const TArray64<RGAccessDeclaration>* GetDeclaredPassAccesses(std::string_view passName) const;

        // Returns the most recent pass that wrote the named resource during
        // BuildFrameGraph's Setup loop, or an empty string if none. Updated
        // incrementally as each pass's Setup runs, so a downstream RMW pass
        // can call this from its own Setup to discover its predecessor and
        // emit an explicit DependsOnPass edge without the pipeline builder
        // needing to wire pass pointers via class-specific setters.
        [[nodiscard]] auto GetLastWriterPassName(std::string_view resourceName) const -> const FString&;
        [[nodiscard]] bool IsTextureHandleCurrent(RGTextureHandle handle) const;
        [[nodiscard]] bool IsBufferHandleCurrent(RGBufferHandle handle) const;
        [[nodiscard]] bool IsFramebufferHandleCurrent(RGFramebufferHandle handle) const;

        // -------------------------------------------------------------------
        // Typed import / resolve / extract API
        // -------------------------------------------------------------------
        // Import a physical GL texture into the graph under a canonical name.
        // Returns a typed handle that can be stored in the FrameBlackboard or
        // passed to pass DeclareRead/DeclareWrite via the string overload.
        // `textureID == 0` is accepted for optional resources (e.g. velocity
        // when no velocity buffer exists) — the handle is still valid but
        // resolve will return 0.
        [[nodiscard]] RGTextureHandle ImportTexture(std::string_view name, u32 textureID,
                                                    const RGResourceDesc& desc = {});

        // Handle-taking sibling. A resource migrates its whole chain at once —
        // created through a ...Handle creator, imported here, read back through
        // ResolveTextureHandle, bound through the handle overload.
        [[nodiscard]] RGTextureHandle ImportTextureHandle(std::string_view name, RHI::ResourceHandle texture,
                                                          const RGResourceDesc& desc);

        // Import a physical Framebuffer. `fb` may be null for optional targets.
        [[nodiscard]] RGFramebufferHandle ImportFramebuffer(std::string_view name,
                                                            const Ref<Framebuffer>& fb,
                                                            const RGResourceDesc& desc = {});

        // Create a texture view that resolves to a framebuffer colour
        // attachment. The returned texture handle shares the framebuffer's
        // physical storage and is intended for explicit attachment-level graph
        // declarations (for example OIT accum/revealage views over one MRT).
        [[nodiscard]] RGTextureHandle CreateFramebufferAttachmentView(std::string_view name,
                                                                      RGFramebufferHandle framebufferHandle,
                                                                      u32 colorAttachmentIndex);

        // Create a texture view that resolves to a framebuffer depth
        // attachment. The returned texture handle shares the framebuffer's
        // physical storage and is intended for explicit depth-view modelling
        // (for example deferred SceneDepth / SceneDepthMS attachment views).
        [[nodiscard]] RGTextureHandle CreateFramebufferDepthAttachmentView(std::string_view name,
                                                                           RGFramebufferHandle framebufferHandle);

        // Create a logical single-mip texture view over an existing texture
        // resource. The returned handle participates in graph declarations as
        // its own resource while preserving the parent texture's storage and
        // descriptor metadata. Under the GL backend this currently resolves to
        // the parent texture object; callers that need a specific mip still
        // select it explicitly when binding images/framebuffers.
        [[nodiscard]] RGTextureHandle CreateTextureMipView(std::string_view name,
                                                           RGTextureHandle textureHandle,
                                                           u32 mipLevel);

        // Create a logical single-layer texture-array view over an existing
        // Texture2DArray resource. Like mip views, the returned handle models
        // the declaration surface as its own resource while still resolving to
        // the parent texture object under the current GL backend.
        [[nodiscard]] RGTextureHandle CreateTextureArrayLayerView(std::string_view name,
                                                                  RGTextureHandle textureHandle,
                                                                  u32 layerIndex);

        // The array layer / cube face a *subresource view* resource addresses
        // within its parent texture, or 0 for any other resource (issue #607).
        //
        // ResolveTexture() deliberately returns the PARENT texture object for a
        // layer/face view — that is what a sampler binding wants. A CPU readback
        // (glGetTextureSubImage) does NOT: given only the parent id it reads
        // layer 0, so capturing "ShadowMapCSMCascade3" would silently hand back
        // cascade 0's pixels — a confidently wrong answer, not an error. Callers
        // that read a view back must apply this offset themselves.
        [[nodiscard]] u32 GetTextureViewLayerIndex(std::string_view name) const;

        // Create a logical single-face cube texture view over an existing
        // TextureCube resource. The handle participates in declarations as a
        // face-scoped resource while resolving to the parent cubemap object in
        // the current GL backend.
        [[nodiscard]] RGTextureHandle CreateTextureCubeFaceView(std::string_view name,
                                                                RGTextureHandle textureHandle,
                                                                u32 faceIndex);

        // Create a logical single-sample resolve view over an existing
        // multisample texture resource. The returned handle participates in
        // declarations as its own resource, resolves to `resolvedTextureHandle`
        // under the current GL backend, and inherits producer ordering from
        // `multisampleTextureHandle` so MSAA source writers can feed resolved
        // readers without inventing a parallel naming scheme.
        [[nodiscard]] RGTextureHandle CreateTextureMultisampleResolveView(std::string_view name,
                                                                          RGTextureHandle multisampleTextureHandle,
                                                                          RGTextureHandle resolvedTextureHandle);

        // Import a UBO or SSBO by its GL name/binding.
        [[nodiscard]] RGBufferHandle ImportBuffer(std::string_view name, u32 bufferID,
                                                  const RGResourceDesc& desc = {});

        [[nodiscard("Use the imported buffer identity")]] RGBufferHandle ImportBufferHandle(std::string_view name, RHI::ResourceHandle buffer,
                                                                                            const RGResourceDesc& desc = {});

        // Import a temporal history texture (same as ImportTexture but records
        // the IsHistory flag so the debug dump can distinguish live from history
        // resources). Returns an invalid handle when `textureID == 0`.
        [[nodiscard]] RGTextureHandle ImportHistory(std::string_view name, u32 textureID,
                                                    const RGResourceDesc& desc = {});
        // Identity form. Same "alternatives, never both" contract as
        // ImportTextureHandle — the history resource carries an identity and
        // resolves natively to 0, which the diagnostics fall back through.
        [[nodiscard]] RGTextureHandle ImportHistoryHandle(std::string_view name, RHI::ResourceHandle texture,
                                                          const RGResourceDesc& desc = {});

        // Resolve a handle back to its physical texture ID.
        // Returns 0 for an invalid handle or a handle whose backing resource
        // was imported with textureID == 0.
        [[nodiscard]] u32 ResolveTexture(RGTextureHandle handle) const;
        // Identity form. Returns the null handle for an entry imported as a
        // native id — those have no handle to give, which is why a resource's
        // consumers migrate together with its importer.
        [[nodiscard]] RHI::ResourceHandle ResolveTextureHandle(RGTextureHandle handle) const;

        // Resolve a handle back to its physical Framebuffer.
        // Returns nullptr for an invalid handle or a null-imported framebuffer.
        [[nodiscard]] Ref<Framebuffer> ResolveFramebuffer(RGFramebufferHandle handle) const;

        // Resolve a handle back to its physical buffer ID.
        // Returns 0 for an invalid handle.
        [[nodiscard]] u32 ResolveBuffer(RGBufferHandle handle) const;

        // The IDENTITY twin of ResolveBuffer, mirroring ResolveTextureHandle
        // (issue #890). A buffer resource carries both currencies wherever the
        // graph itself does the setting; a native-only ImportBuffer keeps a
        // null handle, exactly as PhysicalBuffer documents. Needed because a
        // diagnostic must not decide "unbacked" from a native id: every Vulkan
        // buffer class answers 0 to GetRendererID() by design.
        [[nodiscard]] RHI::ResourceHandle ResolveBufferHandle(RGBufferHandle handle) const;

        // Resolve a typed handle back to its current graph resource name.
        // For opt-in versioned writes this may be a derived version name
        // rather than the original canonical blackboard/import name.
        // Returns empty when the handle is invalid or stale.
        // Returns an owning FString by value (not a string_view into slot
        // storage). Callers frequently hold the result across calls that
        // mutate the handle-slot vectors (e.g. AllocateTransient*),
        // which can realloc and invalidate any view into a slot's inline
        // SSO buffer — yielding a heap-use-after-free that sanitizer builds
        // (TSan/ASan) catch reliably. Returning by value makes the API
        // safe-by-construction; the SSO buffer of the returned string lives
        // in the caller's stack frame and is unaffected by graph mutations.
        [[nodiscard]] FString GetResourceName(RGTextureHandle handle) const;
        [[nodiscard]] FString GetResourceName(RGFramebufferHandle handle) const;
        [[nodiscard]] FString GetResourceName(RGBufferHandle handle) const;

        // Queue an extraction callback that fires after Execute() completes.
        // The callback receives the resolved texture ID. Useful for persisting
        // a resource across frames (e.g. TAA history write-back).
        void ExtractTexture(RGTextureHandle handle, std::function<void(u32)> callback);

        struct ExternalTextureSinkContract
        {
            FString SourceResource;
            RGResourceHandle::Kind SourceKind = RGResourceHandle::Kind::Unknown;
            u32 ColorAttachmentIndex = 0;
            bool SourceReachable = false;
        };

        // Register a persistent sink texture for a current-frame resource.
        // Unlike temporal histories, this does not create a previous-frame
        // readable import — it simply copies the named source resource into a
        // caller-owned texture after Execute() completes.
        void RegisterExternalTextureSink(RGTextureHandle sourceHandle,
                                         RHI::ResourceHandle texture,
                                         u32 width,
                                         u32 height,
                                         bool* validFlag = nullptr);
        void RegisterExternalTextureSink(RGFramebufferHandle sourceHandle,
                                         RHI::ResourceHandle texture,
                                         u32 width,
                                         u32 height,
                                         u32 colorAttachmentIndex = 0,
                                         bool* validFlag = nullptr);
        void RegisterExternalTextureSink(std::string_view sourceResource,
                                         RHI::ResourceHandle texture,
                                         u32 width,
                                         u32 height,
                                         u32 colorAttachmentIndex = 0,
                                         bool* validFlag = nullptr);
        [[nodiscard]] std::span<const ExternalTextureSinkContract> GetExternalTextureSinkContracts() const
        {
            return { m_ExternalTextureSinkContracts.GetData(), static_cast<sizet>(m_ExternalTextureSinkContracts.Num()) };
        }

        // Register a persistent sink texture for a temporal history resource.
        // This allows the graph to write next-frame history even when the
        // previous-frame history was not imported as a readable input.
        void RegisterHistoryTextureSink(std::string_view historyResource,
                                        RHI::ResourceHandle texture,
                                        u32 width,
                                        u32 height,
                                        bool* validFlag = nullptr);

        struct TemporalHistoryBinding
        {
            TemporalHistoryToken Token{};
            RGTextureHandle Previous{};
            bool Valid = false;
        };

        // Persistent history storage is owned here rather than by an effect or
        // by the transient pool. First-use histories still register a sink, but
        // Previous remains invalid until a reachable extraction completes.
        [[nodiscard]] TemporalHistoryBinding AcquireTemporalHistory(
            const TemporalHistoryKey& key,
            TemporalHistoryDescriptor descriptor,
            TemporalHistoryDependency dependencies,
            std::string_view debugName);
        void ExtractTemporalHistory(TemporalHistoryToken token, RGTextureHandle sourceHandle);
        void ExtractTemporalHistory(TemporalHistoryToken token, RGFramebufferHandle sourceHandle,
                                    u32 colorAttachmentIndex = 0);
        u32 InvalidateTemporalHistories(TemporalHistoryInvalidationCause cause,
                                        std::optional<TemporalHistoryEffect> effect = std::nullopt);
        // TemporalHistoryRegistry::Release, plus the history's sink, whose
        // texture handle the release just made dangling.
        bool ReleaseTemporalHistory(const TemporalHistoryKey& key, TemporalHistoryInvalidationCause cause);
        // The populate sweep (TemporalHistoryRegistry::BeginPopulate /
        // ReleaseUnacquired), plus the released histories' sinks. Called at the
        // start and the end of PopulateBlackboard's body.
        void BeginTemporalHistoryPopulate();
        u32 ReleaseUnacquiredTemporalHistories(TemporalHistoryInvalidationCause cause);
        // One frame of an external lineage (TemporalHistoryRegistry::
        // AcquireExternal), in two halves around the frame's execution, so the
        // first sees every invalidation the frame raised before it and the
        // second knows whether the owning pass produced anything.
        // BeginTemporalLineage answers whether the lineage continues into this
        // frame; EndTemporalLineage marks it produced, or breaks it when the
        // pass did not run.
        [[nodiscard]] bool BeginTemporalLineage(const TemporalHistoryKey& key, TemporalHistoryDescriptor descriptor,
                                                TemporalHistoryDependency dependencies, std::string_view debugName);
        void EndTemporalLineage(const TemporalHistoryKey& key, bool produced);

        // Bring every history sink's token to its history's CURRENT generation
        // (issue #1333). A sink latches its token when PopulateBlackboard
        // acquires the history, and PopulateBlackboard is skipped while the
        // declaration key holds. The key tracks whether a history is VALID, not
        // its generation, so an invalidation of an already-invalid history
        // (continuous camera or object motion under the path tracer) leaves the
        // key, and the latched token, unchanged; the token is then stale,
        // MarkProduced rejects it on every frame, and the history never comes
        // back. Call once per frame after the configuration is captured: an
        // invalidation later in the frame still rejects this frame's output,
        // which is what an invalidation is for. A sink whose texture is no
        // longer the history's (a descriptor change recreated it) keeps its old
        // token and is left for the next populate to re-register.
        void RefreshHistorySinkTokens();
        [[nodiscard]] const TemporalHistoryRegistry& GetTemporalHistoryRegistry() const
        {
            return m_TemporalHistoryRegistry;
        }
        // This graph renders one scene view (ADR 0026): its histories are keyed
        // by that view. See TemporalHistoryRegistry::BindToView.
        void BindTemporalHistoriesToView(u64 view)
        {
            m_TemporalHistoryRegistry.BindToView(view);
        }

        // Memory report (issue #1342), all format estimates. The transient plan's LOGICAL
        // bytes (every allocating entry at its own size) against the PHYSICAL bytes of its
        // alias slots (one object per slot): the difference is what aliasing saves.
        struct TransientAliasBytes
        {
            u64 LogicalBytes = 0;
            u64 PhysicalBytes = 0;
            u32 Entries = 0;
            u32 Slots = 0;
            bool AliasingDisabled = false;
        };
        [[nodiscard]] TransientAliasBytes ComputeTransientAliasBytes() const;
        // This graph's capacity-versus-demand rows: the transient pool, and the temporal
        // histories per effect. Registered with RendererMemoryTracker by Init().
        void AppendMemoryCapacityRows(TArray<MemoryCapacityRow>& rows) const;

        // The screen-sized bytes this graph holds that no formula derives from a
        // configuration (issue #1343): what memory admission rescales for a
        // resize. Format estimates, cheap enough to take after a frame.
        struct ScreenMemoryUsage
        {
            // Persistent pass targets (the scene MRT, the AO chains, the post
            // chain); pooled transients a pass borrowed are not among them.
            u64 NodeTargetBytes = 0;
            // What the last completed frame acquired from the transient pool,
            // and what the pool holds beyond that.
            u64 TransientDemandBytes = 0;
            u64 TransientSlackBytes = 0;
            // Texture-backed registry histories, by TemporalHistoryEffect.
            std::array<u64, 10> HistoryBytesByEffect{};
        };
        [[nodiscard]] ScreenMemoryUsage MeasureScreenMemory() const;

        // Queue a texture extraction that explicitly writes back into a named
        // imported history resource for the next frame. The callback receives
        // the resolved source texture ID after Execute() completes.
        struct TemporalHistoryContract
        {
            enum class SourceKind : u8
            {
                Texture,
                Framebuffer,
            };

            FString HistoryResource; ///< canonical imported-history name (previous-frame input)
            FString SourceResource;  ///< current-frame resource extracted for next-frame reuse
            SourceKind Kind = SourceKind::Texture;
            u32 ColorAttachmentIndex = 0;
            bool HistoryImported = false;
            bool SourceReachable = false;
        };
        void ExtractHistoryTexture(std::string_view historyResource,
                                   RGTextureHandle sourceHandle);
        void ExtractHistoryTexture(std::string_view historyResource,
                                   RGTextureHandle sourceHandle,
                                   std::function<void(u32)> callback);
        void ExtractHistoryTexture(std::string_view historyResource,
                                   RGFramebufferHandle sourceHandle,
                                   u32 colorAttachmentIndex = 0);
        void ExtractHistoryTexture(std::string_view historyResource,
                                   RGFramebufferHandle sourceHandle,
                                   std::function<void(u32)> callback,
                                   u32 colorAttachmentIndex = 0);
        [[nodiscard]] std::span<const TemporalHistoryContract> GetTemporalHistoryContracts() const
        {
            return { m_TemporalHistoryContracts.GetData(), static_cast<sizet>(m_TemporalHistoryContracts.Num()) };
        }

        // Queue a framebuffer extraction callback.
        void ExtractFramebuffer(RGFramebufferHandle handle, std::function<void(Ref<Framebuffer>)> callback);

        // Fire all pending extraction callbacks and clear the queue.
        // Called automatically by Execute() after all passes have run.
        void FlushExtractions();

        // -------------------------------------------------------------------
        // Frame blackboard
        // -------------------------------------------------------------------
        // Frame blackboard
        // -------------------------------------------------------------------
        // The blackboard is populated by RenderPipeline::PopulateBlackboard(...)
        // at the start of each frame. Passes must not write to the
        // blackboard directly — they only read handles from it to feed their
        // DeclareRead/DeclareWrite calls, or to resolve physical resources
        // via ResolveTexture/ResolveFramebuffer inside Execute().
        [[nodiscard]] FrameBlackboard& GetBlackboard()
        {
            return m_Blackboard;
        }
        [[nodiscard]] const FrameBlackboard& GetBlackboard() const
        {
            return m_Blackboard;
        }
        void ClearBlackboard()
        {
            m_Blackboard.Reset();
        }

        // Monotonic generation of the current topology; bumped whenever the
        // graph is torn down (ResetTopology / Reset), which also wipes the
        // blackboard and imported-resource maps. Hash this into any external
        // per-frame cache that assumes the blackboard survived between calls
        // so a reconfigure invalidates it even when nothing else changed.
        [[nodiscard]] u64 GetTopologyGeneration() const
        {
            return m_TopologyGeneration;
        }

        // -------------------------------------------------------------------
        // Transient resource pool access
        // -------------------------------------------------------------------
        // Get the transient pool for acquiring/releasing resources.
        // Call ReleaseAll() after frame execution to return acquired resources.
        [[nodiscard]] TransientPool& GetTransientPool()
        {
            return m_TransientPool;
        }

        // Single chokepoint for the "a graph node's framebuffer changed size =>
        // the transient pool must be evicted" rule (issue #563). The pool keys
        // its buckets by full spec (incl. width/height), so any node resize can
        // leave stale-size (and paired stale-size) transients that the
        // alias-group resolver then hands to a downstream pass. Resize() calls
        // this after its node-resize loop; call sites that resize a node's
        // framebuffer OUT OF BAND — without going through Resize(), e.g.
        // RenderPipeline's FSR1 scene-band resize on a runtime Upscale-mode
        // toggle — must call this instead of reaching into GetTransientPool()
        // directly, so every direct-resize path shares one eviction decision.
        void NotifyNodeFramebufferResized()
        {
            m_TransientPool.Clear();
        }

        // Evict the pool at the start of the next Execute() instead of now.
        // Any clear OUTSIDE Execute hands pooled objects to the Vulkan deferred
        // reclaim one generation too early, because a pooled object is used by
        // one frame more than the pool knows:
        //   * mid-frame (an MCP tool, the editor UI): this frame's passes have
        //     already recorded commands against the objects;
        //   * at the top of a frame (a cvar change callback): the editor
        //     viewport's ImGui::Image is built BEFORE the frame's graph runs, so
        //     it samples the previous frame's UIComposite -- a pooled image --
        //     by raw texture id, and that frame is recorded after the clear.
        // Either way the reclaim's two-generation wait expires while a command
        // buffer that uses the image is in flight (VUID-vkDestroyImage-image-
        // 01000). Inside Execute the enqueue lands after this frame's fence
        // advance, and two generations later every frame that could name the
        // object has completed. Found by the renderer state-machine harness's
        // live Vulkan replay (#1349).
        void RequestTransientPoolClear()
        {
            m_TransientPoolClearRequested = true;
        }

        // -------------------------------------------------------------------
        // Builder support for transient resource allocation
        // -------------------------------------------------------------------
        // Allocate a handle for a new transient (virtual) resource.
        // The physical resource is allocated and managed by the graph's
        // transient pool. Until then, these are stubs.
        [[nodiscard]] RGTextureHandle AllocateTransientTextureHandle(std::string_view name, const RGResourceDesc& desc);
        [[nodiscard]] RGFramebufferHandle AllocateTransientFramebufferHandle(std::string_view name, const RGResourceDesc& desc);
        [[nodiscard]] RGBufferHandle AllocateTransientBufferHandle(std::string_view name, const RGResourceDesc& desc);

        // -------------------------------------------------------------------
        // Pre-build transient resource declaration
        // -------------------------------------------------------------------
        // Declare a transient texture resource BEFORE BuildFrameGraph().
        // Suitable for use during frame-blackboard population where a stable
        // handle is needed before pass setup callbacks run. Returns a stable
        // RGTextureHandle that remains valid until the graph is reset.
        [[nodiscard]] RGTextureHandle DeclareTransientTexture(std::string_view name, const RGResourceDesc& desc);

        // Declare a transient texture resource that resolves to caller-
        // supplied physical backing for this frame. The graph still treats
        // the resource as frame-local/transient for lifetime/diagnostic
        // purposes, but skips transient-pool materialization and resolves the
        // handle to the provided texture object.
        //
        // BOTH currencies, not one — the same correction slice 7 made for the
        // transient planner. `PhysicalTexture`'s "TextureID and Handle are
        // ALTERNATIVES" rule is right for an IMPORT, where the importer only
        // ever has one of them and neither is derivable from the other. It is
        // wrong here for exactly the reason it was wrong there: the caller
        // holds the resource object and reads both off it in one statement, so
        // nothing is derived and nothing can drift. Supplying only the native
        // id would make ResolveTextureHandle answer "null" for this resource,
        // and its consumers (DeferredLightingPass' shadow binds) would silently
        // fall back to the placeholder — shadows gone, no error, no test.
        [[nodiscard]] RGTextureHandle DeclareTransientTexture(std::string_view name,
                                                              const RGResourceDesc& desc,
                                                              u32 backingTextureID,
                                                              RHI::ResourceHandle backingTexture = {});

        // Declare a transient framebuffer resource BEFORE BuildFrameGraph().
        // Suitable for use during frame-blackboard population (e.g. OIT MRT
        // buffers, post-process outputs) where a stable handle is needed
        // before pass setup callbacks run. MRT framebuffers: set
        // desc.Attachments with
        // one RGResourceFormat per attachment (RT0, RT1, …, Depth).
        // Returns a stable RGFramebufferHandle that remains valid until the
        // graph is reset. Calling this after EnsureResourceRegistryBuilt()
        // marks the registry dirty so the next GetXxxHandle() re-builds.
        [[nodiscard]] RGFramebufferHandle DeclareTransientFramebuffer(std::string_view name, const RGResourceDesc& desc);

        // Declare a transient framebuffer resource that resolves to caller-
        // supplied physical backing for this frame. The graph still treats
        // the resource as frame-local/transient for lifetime/diagnostic
        // purposes, but skips transient-pool materialization and resolves the
        // handle to the provided framebuffer object.
        [[nodiscard]] RGFramebufferHandle DeclareTransientFramebuffer(std::string_view name,
                                                                      const RGResourceDesc& desc,
                                                                      const Ref<Framebuffer>& backingFramebuffer);

        struct TransientPlanEntry
        {
            FString Resource;
            RGResourceHandle::Kind Kind = RGResourceHandle::Kind::Unknown;
            u32 FirstPassIndex = std::numeric_limits<u32>::max();
            u32 LastPassIndex = 0;
            FString FirstPass;
            FString LastPass;
            FString AliasGroup;
            u32 AliasSlot = std::numeric_limits<u32>::max();
            u64 EstimatedBytes = 0;
            bool Reachable = false;
            bool WillAllocate = false;
            FString SkipReason;
        };

        [[nodiscard]] std::span<const TransientPlanEntry> GetTransientPlan() const
        {
            return { m_TransientPlan.GetData(), static_cast<sizet>(m_TransientPlan.Num()) };
        }

        // `versioned name -> source name` for every WriteNewVersion rename in the
        // current topology. A version is a RENAME of the same physical resource,
        // never an allocation (see docs/agent-rules/render-graph-transient-aliasing.md),
        // so a diagnostic that lists plan entries must be able to say "this name
        // is an alias of that one" rather than reporting a mysterious
        // `SkipReason = "version-alias"` with no target. Exposed for
        // `olo_render_transient_plan` (issue #607).
        [[nodiscard]] const RGTransparentStringMap<FString>& GetVersionAliasTargets() const
        {
            return m_VersionAliasTargets;
        }

        // -------------------------------------------------------------------
        // Transient-corruption debug instruments (runtime-settable)
        // -------------------------------------------------------------------
        // The two permanent instruments from the one-frame black-square hunt.
        // Both used to be latched `static const bool` reads of OLO_RG_POISON_TRANSIENTS
        // / OLO_RG_DISABLE_ALIASING, so flipping either meant an editor restart —
        // which is exactly the wrong ergonomics for a diagnosis that takes seconds
        // against a LIVE editor (issue #607). The env vars still seed the initial
        // value on first read, so every existing launch recipe keeps working; a
        // runtime Set overrides them for the rest of the session.
        //
        //   PoisonTransients — clear every pool-acquired transient texture / FBO
        //     colour attachment to a per-resource hue at materialize time. Any
        //     texel reaching a consumer without being written THIS frame is
        //     unmistakable, and its colour names the resource it leaked from
        //     (PoisonColorNameForResource is the pure mapping, so a caller can
        //     report the whole map without waiting for each resource to be logged).
        //   DisableAliasing — every transient gets its own physical backing. If an
        //     artifact disappears under this switch, the planner's lifetime
        //     analysis let two live resources share one GPU object.
        //
        // Both are read fresh at each MaterializeTransientResources, so a change
        // takes effect on the next rendered frame. Flipping DisableAliasing needs
        // the pool evicted -- pooled objects acquired under the previous policy are
        // still bucketed and would be handed back out under the new one -- and the
        // setter arranges it: the OLO_RG_DISABLE_ALIASING change callback
        // (Renderer3DLifecycle.cpp) calls RequestTransientPoolClear(). A caller
        // must not clear the pool itself; see RequestTransientPoolClear for why.
        struct TransientDebugFlags
        {
            bool PoisonTransients = false;
            bool DisableAliasing = false;
        };

        [[nodiscard]] static TransientDebugFlags GetTransientDebugFlags();
        static void SetTransientDebugFlags(const TransientDebugFlags& flags);

        // The poison hue a resource name maps to (12-colour palette keyed by an
        // FNV-1a hash of the name). Pure — same answer whether or not poison mode
        // is on, and whether or not the resource has been materialized yet.
        [[nodiscard]] static std::string_view PoisonColorNameForResource(std::string_view resourceName);

        // -------------------------------------------------------------------
        // Per-frame graph building
        // -------------------------------------------------------------------
        // Build the frame graph by running all graph-native node setup callbacks.
        // Each setup callback declares its resource reads/writes to the builder.
        // After setup, the graph is topologically ordered and ready to execute.
        //
        // `cacheFingerprint` is an optional caller-supplied hash of the inputs
        // that affect the per-pass Setup() output. When non-zero, the result
        // of a successful build is cached; on subsequent calls with the same
        // fingerprint (and no externally-marked topology changes) the entire
        // body — Setup loop, reachability, barrier plan, transient plan,
        // submission plan — is skipped. Pass 0 (default) to opt out.
        void BuildFrameGraph(u64 cacheFingerprint = 0u);

        // Marks the cached BuildFrameGraph output as invalid. Call from
        // operations whose effect on the build cannot be captured in the
        // caller's fingerprint (typically node insertion/removal).
        void InvalidateBuildFrameGraphCache()
        {
            m_HasValidBuildFrameGraphCache = false;
        }

        // Whether BuildFrameGraph(key) would return from the cache. Used by the
        // declaration-cache verifier (issue #1333) to know that a frame is
        // about to be served from a cached build.
        [[nodiscard]] bool HasValidBuildFrameGraphCache(const u64 key) const
        {
            return key != 0u && m_HasValidBuildFrameGraphCache && !m_DependencyGraphDirty &&
                   key == m_LastBuildFrameGraphFingerprint;
        }

        // Counts of BuildFrameGraph calls that compiled (ran every Setup) and
        // that were served from the cache, since construction.
        struct BuildCacheCounters
        {
            u64 Compiles = 0;
            u64 CacheHits = 0;
        };

        [[nodiscard]] const BuildCacheCounters& GetBuildCacheCounters() const
        {
            return m_BuildCacheCounters;
        }

        // One labelled component of the compiled-plan digest: a pass
        // ("pass:<name>") or a resource ("resource:<name>").
        struct PlanDigestEntry
        {
            std::string Label;
            u64 Digest = 0;
        };

        // A digest of everything a build decides that a cached build would
        // reuse (issue #1333): per pass, its declared accesses, feedbacks,
        // dependencies, culled state and position; per resource, its transient
        // or imported descriptor, the identity an import is bound to, and its
        // history sink. Two builds from the same configuration must produce
        // the same digest, so a cached build whose digest differs from a
        // forced rebuild's is stale. It deliberately excludes handle slot
        // indices and generations, which change on every rebuild without
        // changing what is declared, and history token generations, which are
        // execution data.
        //
        // `entries`, when given, receives one entry per pass and per resource,
        // sorted by label, so two digests can be diffed by name.
        [[nodiscard]] u64 ComputeCompiledPlanDigest(std::vector<PlanDigestEntry>* entries = nullptr) const;

        struct FrameBuildStats
        {
            u32 PassesVisited = 0;
            u32 DeclaredReads = 0;
            u32 DeclaredWrites = 0;
            u32 DerivedEdges = 0;
            u32 OrderSensitiveResults = 0;
        };

        [[nodiscard]] const FrameBuildStats& GetLastBuildStats() const
        {
            return m_LastBuildStats;
        }

        enum class BuildDiagnosticKind
        {
            RegistrationOrderSensitivity,
        };

        struct BuildDiagnostic
        {
            BuildDiagnosticKind Kind = BuildDiagnosticKind::RegistrationOrderSensitivity;
            FString Resource;
            FString CurrentBeforePass;
            FString CurrentAfterPass;
            FString AlternateBeforePass;
            FString AlternateAfterPass;
            FString Message;
        };

        [[nodiscard]] std::span<const BuildDiagnostic> GetBuildDiagnostics() const
        {
            return { m_BuildDiagnostics.GetData(), static_cast<sizet>(m_BuildDiagnostics.Num()) };
        }

        struct PlannedBarrier
        {
            FString BeforePass;
            FString Resource;
            MemoryBarrierFlags Flags = MemoryBarrierFlags::None;
            RGSubresourceRange Range; ///< subresource range from the consuming access declaration

            // The consumer's access, captured AT EMISSION (ADR 0011 §1.5).
            // For a read-after-write barrier this is the consumer's
            // read access; for a write-after-write barrier it is the
            // consumer's WRITE access — which is exactly what the old
            // transition-building rescan could not recover (it looked only at
            // read declarations and silently defaulted a WAW consumer to
            // ShaderSample). Capturing it here kills that defect at the
            // source instead of patching the rescan.
            RHI::Access ToAccess = RHI::Access::Undefined;
        };

        struct ExecutionTiming
        {
            FString NodeName;
            f64 CpuMs = 0.0;
        };

        [[nodiscard]] std::span<const PlannedBarrier> GetPlannedBarriers() const
        {
            return { m_PlannedBarriers.GetData(), static_cast<sizet>(m_PlannedBarriers.Num()) };
        }

        enum class BarrierDiagnosticKind
        {
            MissingProducer,
            CulledProducer,
            UnmappedTransition,
            StaleExtractionHandle,
            ExtractionOfCulledResource,
            InvalidHistoryContract,
        };

        struct BarrierDiagnostic
        {
            BarrierDiagnosticKind Kind = BarrierDiagnosticKind::MissingProducer;
            FString PassName;
            FString Resource;
            FString Message;
        };

        [[nodiscard]] std::span<const BarrierDiagnostic> GetBarrierDiagnostics() const
        {
            return { m_BarrierDiagnostics.GetData(), static_cast<sizet>(m_BarrierDiagnostics.Num()) };
        }

        [[nodiscard]] std::span<const ExecutionTiming> GetLastExecutionTimings() const
        {
            return { m_LastExecutionTimings.GetData(), static_cast<sizet>(m_LastExecutionTimings.Num()) };
        }

        struct ResolveFailure
        {
            FString PassName;
            FString Reason;
            u32 Count = 0;
        };

        // Record execute-path resource-resolution failures (invalid or stale
        // typed handles, null framebuffer resolves, invalid history sources,
        // and similar graph-contract violations).
        void RecordResolveFailure(std::string_view passName, std::string_view reason) const;

        [[nodiscard]] std::span<const ResolveFailure> GetResolveFailures() const
        {
            return { m_ResolveFailures.GetData(), static_cast<sizet>(m_ResolveFailures.Num()) };
        }

        // Get the list of passes that were culled in the last reachability
        // analysis. Useful for debugging and frame-capture metadata.
        [[nodiscard]] std::span<const FString> GetCulledPasses() const
        {
            return { m_CulledPasses.GetData(), static_cast<sizet>(m_CulledPasses.Num()) };
        }

        // -------------------------------------------------------------------
        // Out-of-band boundaries (issue #1331) — see RenderGraphOutOfBand.h
        // -------------------------------------------------------------------
        // Every production boundary is registered at construction. A test
        // registers its own; the descriptor's strings must outlive the graph.
        void RegisterOutOfBandBoundary(const RGOutOfBandBoundary& boundary);
        [[nodiscard]] const RGOutOfBandBoundary* FindOutOfBandBoundary(std::string_view name) const;
        [[nodiscard]] TArray64<RGOutOfBandBoundary> GetOutOfBandBoundaries() const;

        // What `passName` declared in its last compiled Setup(). Empty for a
        // pass that declared none.
        [[nodiscard]] std::span<const RGOutOfBandDeclaration> GetPassOutOfBandDeclarations(std::string_view passName) const;

        // The ledger RGOutOfBand::Note() records into while this graph is the
        // active one (RGOutOfBand::SetActiveLedger).
        [[nodiscard]] RGOutOfBandLedger& GetOutOfBandLedger()
        {
            return m_OutOfBandLedger;
        }

        // Compare the ledger's last frame against the compiled declarations
        // and the boundary registry: an access nobody declared, an access
        // from a frame phase the boundary does not allow, a current-frame
        // read that ran before a writer, or a previous-frame read that ran
        // after one. Logged once per distinct result.
        [[nodiscard]] TArray64<Hazard> ValidateOutOfBandLedger();

        // A graph resource read by frame work that runs AFTER Execute (the
        // epilogue), such as the final occlusion-pyramid rebuild reading the
        // scene depth. Declared before BuildFrameGraph and kept until cleared:
        // it roots the resource's writers, keeps its transient backing alive
        // to the end of the frame, and is resolved before the pool releases
        // it. `consumer` names the epilogue work for the schedule.
        void DeclareFrameEpilogueRead(std::string_view resourceName, std::string_view consumer);
        void ClearFrameEpilogueReads();
        void RemoveFrameEpilogueRead(std::string_view resourceName);
        [[nodiscard]] bool HasFrameEpilogueRead(std::string_view resourceName) const;
        // The physical object the declared resource resolved to this frame;
        // null / invalid when it was not declared or did not resolve.
        [[nodiscard]] Ref<Framebuffer> GetFrameEpilogueFramebuffer(std::string_view resourceName) const;
        [[nodiscard]] RHI::ResourceHandle GetFrameEpilogueTexture(std::string_view resourceName) const;

        struct FrameEpilogueRead
        {
            FString Resource;
            FString Consumer;
        };

        [[nodiscard]] std::span<const FrameEpilogueRead> GetFrameEpilogueReads() const
        {
            return { m_FrameEpilogueReads.GetData(), static_cast<sizet>(m_FrameEpilogueReads.Num()) };
        }

        // The exposed out-of-band schedule: every pass in execution order with
        // its side effects and out-of-band declarations, every boundary with
        // its in-graph producers / consumers and frame-phase uses, the frame
        // prologue / epilogue work, the epilogue reads, and the last ledger
        // result. Culled passes are listed as culled.
        [[nodiscard]] std::string ExportOutOfBandScheduleJson() const;

        // -------------------------------------------------------------------
        // Debug — Post-pass execution hooks
        // -------------------------------------------------------------------
        // Fired after each pass->Execute() returns inside RenderGraph::Execute(),
        // BEFORE the post-pass extraction phase. Used by debug tooling
        // (e.g. RenderGraphFrameCapture, the MCP afterPass snapshot) to snapshot
        // intermediate state. Multiple listeners can coexist, each registered
        // under a distinct key (issue #607 — the debugger's frame capture and
        // the MCP snapshot must not clobber each other's hook). Listeners fire
        // in registration order; a listener must not add/remove hooks from
        // inside its own callback.
        using PostPassHook = std::function<void(std::string_view passName, RenderGraph& graph)>;
        // What the frame's owner publishes for every pass to read without
        // binding it, re-established before each pass runs so that no pass
        // depends on what its predecessor left there. The 3D renderer installs
        // CommandDispatch::PublishFrameCamera; a graph without an owner (a
        // plan-shape test, a device test) installs nothing.
        using PassEntryPublication = void (*)();
        void SetPassEntryPublication(PassEntryPublication publish)
        {
            m_PassEntryPublication = publish;
        }
        void AddPostPassHook(std::string_view key, PostPassHook hook);
        void RemovePostPassHook(std::string_view key);
        // True when ANY post-pass listener is registered. A tool that needs to
        // know whether ITS hook is installed must track that itself (see
        // RenderGraphFrameCapture::IsHookInstalled).
        [[nodiscard]] bool HasPostPassHook() const
        {
            return m_PostPassHooks.Num() != 0;
        }

        // -------------------------------------------------------------------
        // Batch-event hook
        // -------------------------------------------------------------------
        // Fired when Execute() enters (isBegin=true) or exits (isBegin=false)
        // an async-compute batch boundary.  Useful for tests and profiling
        // tooling that need to verify batch boundary placement without a real
        // GL context.  Pass an empty function (or assign {}) to disable.
        using BatchEventCallback = std::function<void(u32 batchIndex, bool isBegin)>;
        void SetBatchEventHook(BatchEventCallback cb)
        {
            m_BatchEventHook = std::move(cb);
        }
        [[nodiscard]] bool HasBatchEventHook() const
        {
            return static_cast<bool>(m_BatchEventHook);
        }

        void SetRuntimeBarrierExecutionEnabled(const bool enabled)
        {
            m_RuntimeBarrierExecutionEnabled = enabled;
        }

        void SetTransientMaterializationEnabled(const bool enabled)
        {
            m_RuntimeTransientMaterializationEnabled = enabled;
        }

        // Set the maximum number of pool objects retained per descriptor bucket
        // after each frame. Excess objects are evicted by TransientPool::Trim()
        // at the end of Execute(). Default = 2 (keeps one spare for same-descriptor
        // overlapping transients; use 1 for the most aggressive trim). A bucket
        // the frame just drawn needed more of keeps that many regardless — the
        // cap bounds idle buckets, never a frame's live demand (issue #1186).
        void SetTransientPoolMaxBucketSize(u32 maxPerBucket)
        {
            m_TransientPoolMaxBucketSize = maxPerBucket;
        }

        [[nodiscard]] u32 GetTransientPoolMaxBucketSize() const
        {
            return m_TransientPoolMaxBucketSize;
        }

        // @brief Dump the current graph as a Graphviz DOT file.
        //
        // Emits a directed graph where nodes are passes (insertion order,
        // with the final pass double-ringed) and edges are coloured by
        // kind — solid black for framebuffer piping (ConnectPass), dashed
        // grey for ordering-only edges (AddExecutionDependency). Useful
        // for one-off visualisation and for debugging RenderGraph topology
        // changes. Render with `dot -Tsvg graph.dot -o graph.svg`.
        //
        // Returns true on success, false if the file could not be written.
        // The call is read-only — it does not force a topo sort.
        [[nodiscard]] bool DumpToDot(const std::string& filePath) const;

        // @brief Dump compiled graph data as JSON (passes/resources/culling/barriers).
        // Useful for automated tooling and richer offline inspection than DOT.
        [[nodiscard]] bool DumpToJson(const std::string& filePath) const;

      private:
        // Returns false if the graph contains a cycle (m_ExecutionOrder will be
        // partial/empty in that case). Callers must abort further work when
        // false is returned — running validators or Execute() against a
        // partial topo order produces misleading diagnostics.
        [[nodiscard]] bool UpdateDependencyGraph();
        void ResolveFinalPass();

        // Compute-pass scheduling hoist.
        // After UpdateDependencyGraph() builds a valid topological order, this
        // method applies a modified Kahn's pass over m_ExecutionOrder: when multiple
        // passes are ready (all predecessors already scheduled), all
        // AsyncComputeCandidate passes are drained before any graphics pass is
        // advanced. The result is a still-valid topological order that gives
        // compute work a head start — simulating what a multi-queue backend
        // would achieve once async-compute scheduling lands.
        // No-ops when no AsyncComputeCandidate pass is present.
        void HoistComputePasses();

      public:
        // -------------------------------------------------------------------
        // Async-compute batch query
        // -------------------------------------------------------------------
        // A batch groups consecutive AsyncComputeCandidate passes from the
        // hoisted execution order together with the fence metadata needed for
        // queue synchronisation:
        //   WaitNodes  — non-batch nodes this batch must wait for before it
        //                 can start (predecessor graphics work).
        //   SignalNodes — non-batch nodes that must wait for this batch to
        //                 finish before they can start (successor graphics work).
        //
        // Backend mapping:
        //   GL 4.6   : glFenceSync after batch; glClientWaitSync before SignalNodes.
        //   Vulkan   : compute VkSubmitInfo with signal semaphores; graphics
        //              VkSubmitInfo with wait semaphores pointing at the batch.
        //   DX12     : D3D12_COMMAND_LIST_TYPE_COMPUTE + fence Signal/Wait pairs.

        // -------------------------------------------------------------------
        // Cross-batch resource dependency surfacing
        // -------------------------------------------------------------------
        // A resource dependency that crosses an async-compute batch boundary.
        //   ExternalNode — the non-batch node on the other side of the fence:
        //     InputResource  → the non-batch node that last WROTE this resource
        //                      before the batch starts (the producer to wait for).
        //     OutputResource → the non-batch node that first READS this resource
        //                      after the batch ends (the consumer that must wait).
        //
        // Backend usage:
        //   Vulkan : each InputResource maps to a wait-semaphore + image-layout
        //            transition on the compute queue.  Each OutputResource maps to
        //            a signal-semaphore + ownership-transfer release/acquire pair.
        //   DX12   : InputResources drive fence Wait() calls; OutputResources
        //            drive fence Signal() calls + resource-barrier transitions.
        struct BatchResourceDependency
        {
            FString ResourceName; ///< virtual resource name registered in the graph
            FString ExternalNode; ///< non-batch node that produces (input) or first consumes (output) this resource
        };

        enum class QueueLane : u8
        {
            Graphics,
            Compute,
            Copy,
        };

        struct AsyncComputeBatch
        {
            TArray64<FString> ComputeNodes;      ///< batch members, in execution order
            TArray64<FString> WaitNodes;         ///< non-batch nodes this batch waits for
            TArray64<FString> SignalNodes;       ///< non-batch nodes that wait for this batch
            QueueLane Lane = QueueLane::Compute; ///< execution lane assignment for this batch
            // Per-resource cross-boundary dependency info
            TArray64<BatchResourceDependency> InputResources;  ///< resources entering the batch from outside
            TArray64<BatchResourceDependency> OutputResources; ///< resources leaving the batch to outside
        };

        // Partition the hoisted execution order into async-compute batches.
        // Returns an empty vector when no AsyncComputeCandidate pass exists.
        // Must be called AFTER Execute() (or after a forced topology update)
        // so that HoistComputePasses() has already run.
        [[nodiscard]] TArray64<AsyncComputeBatch> GetAsyncComputeBatches() const;

        // -------------------------------------------------------------------
        // Explicit resource transition records
        // -------------------------------------------------------------------
        // For each planned barrier, captures the before-state (producer's
        // access) and after-state (consumer's access) so explicit-barrier
        // backends can insert the correct image-layout transitions and
        // pipeline-stage masks without re-querying the per-pass
        // access-declaration tables.
        //
        // Each record corresponds one-to-one with an entry in
        // GetPlannedBarriers(): same resource/consumerPass pairing, with the
        // producer's and consumer's accesses added.
        //
        // ADR 0011 §1.5: the pair is typed with the unified
        // RHI::Access lattice, NOT the old RGWriteUsage -> RGReadUsage pair —
        // that pair structurally could not express a write->write transition
        // (the planner emits WAW barriers, and the old record silently
        // defaulted their ToUsage to ShaderSample; harmless on GL where only
        // Flags is read, wrong layout + wrong access mask on Vulkan).
        // RGReadUsage / RGWriteUsage remain the BUILDER's declaration
        // vocabulary; this record is where they unify.
        //
        // Backend mapping:
        //   Vulkan  : (FromAccess, ToAccess, aspect, ReadWhileAttached) →
        //             VkImageMemoryBarrier2 (stage/access masks + old/new
        //             layout). FromAccess == Undefined means the contents may
        //             be discarded (oldLayout UNDEFINED).
        //   GL 4.6  : glMemoryBarrier(Flags) — Flags stays the GL lowering,
        //             derived by the planner exactly as before.
        struct ResourceTransition
        {
            FString ResourceName;                                ///< virtual resource in the graph
            FString ProducerPass;                                ///< last writer before this transition; "external" when only imported
            FString ConsumerPass;                                ///< pass whose access triggers the barrier (barrier inserted before it)
            RHI::Access FromAccess = RHI::Access::Undefined;     ///< producer's access; Undefined for external/first-use (discardable)
            RHI::Access ToAccess = RHI::Access::Undefined;       ///< consumer's access (read OR write — WAW is representable)
            MemoryBarrierFlags Flags = MemoryBarrierFlags::None; ///< the GL lowering, from PlannedBarrier (ADR 0011 §1.5)
            RGSubresourceRange Range;                            ///< subresource range from the consuming access declaration

            // Set when the consuming pass ALSO has this resource declared as
            // an attachment write while reading it (same-pass feedback, e.g.
            // the PCSS blocker search sampling raw depth of the bound depth
            // attachment). The third input of the backend's layout resolution
            // (ADR 0011 §1.5): such a read lowers to
            // DEPTH_STENCIL_READ_ONLY_OPTIMAL / GENERAL, not the plain
            // read-only layout.
            bool ReadWhileAttached = false;

            // Cross-lane sync metadata (release/acquire intent).
            // Set when ProducerPass and ConsumerPass reside on different queue lanes.
            // On GL 4.6 this is informational only; on Vulkan/DX12 it drives
            // ownership-transfer barriers and semaphore waits.
            bool IsCrossLane = false;                     ///< true when producer and consumer are on different queue lanes
            QueueLane ProducerLane = QueueLane::Graphics; ///< lane of the producing pass; Graphics for "external" producers
            QueueLane ConsumerLane = QueueLane::Graphics; ///< lane of the consuming pass
        };

        // -------------------------------------------------------------------
        // Submission-plan IR
        // -------------------------------------------------------------------
        // A backend-portable linearised sequence of operations that a
        // Vulkan/DX12/GL renderer can execute without re-reading the graph
        // topology or barrier tables.
        //
        // Command kinds:
        //   Pass          — submit / execute the named pass on the queue
        //                   indicated by PassWorkType.
        //   MemoryBarrier — insert a pipeline/memory barrier with the given
        //                   flags before the next pass begins.
        //   BatchBegin    — start a new async-compute submission slot;
        //                   backends insert a queue-wait here.
        //   BatchEnd      — close the current async-compute slot;
        //                   backends insert a queue-signal / fence here.
        //   FenceWait     — wait for dependency-derived timeline values before
        //                   recording the consumer pass.
        //   FenceSignal   — signal dependency-derived timeline values after
        //                   recording the producer pass.
        //
        // Backend mapping:
        //   GL 4.6   : BatchEnd → glFenceSync; BatchBegin → glClientWaitSync.
        //              MemoryBarrier → glMemoryBarrier(flags).
        //   Vulkan   : BatchBegin/BatchEnd bound a VkSubmitInfo on the compute
        //              queue with matching wait/signal semaphores.
        //   DX12     : BatchBegin/BatchEnd bound a compute command-list with
        //              fence Signal/Wait pairs.
        //
        // FenceWait/FenceSignal deliberately name DEPENDENCY EDGES rather
        // than async batches. A graphics -> copy edge and a compute ->
        // graphics edge are equally real synchronization work; batches are
        // merely one scheduling heuristic that may group several such edges.
        // The sequential debug lever omits these commands and leaves the
        // existing full memory barriers in place.
        struct FenceEdge
        {
            u32 Index = 0; ///< stable within one compiled submission plan
            FString ProducerPass;
            FString ConsumerPass;
            QueueLane ProducerLane = QueueLane::Graphics;
            QueueLane ConsumerLane = QueueLane::Graphics;
            TArray64<FString> Resources; ///< resources sharing this producer -> consumer edge
        };

        struct SubmissionCommand
        {
            enum class Kind : u8
            {
                Pass,
                MemoryBarrier,
                BatchBegin,
                BatchEnd,
                FenceWait,
                FenceSignal,
            };

            Kind CommandKind = Kind::Pass;
            FString NodeName;                                                     ///< non-empty for Pass commands
            RenderGraphNode* NodePointer = nullptr;                               ///< cached node pointer to avoid map lookups
            MemoryBarrierFlags Barriers = MemoryBarrierFlags::None;               ///< for MemoryBarrier commands: the GL lowering
            u32 BatchIndex = 0;                                                   ///< for BatchBegin/BatchEnd: which async batch
            RenderGraphPassWorkType WorkType = RenderGraphPassWorkType::Graphics; ///< for Pass commands
            QueueLane Lane = QueueLane::Graphics;                                 ///< queue lane assignment for this command
            u32 RecordingGroup = UINT32_MAX;                                      ///< independent CPU recordings; never a GPU queue assignment
            u32 RecordingLane = UINT32_MAX;                                       ///< dense item index inside RecordingGroup (Pass commands only)

            // For MemoryBarrier commands: the per-resource transitions this
            // barrier covers, deduplicated on (resource, range, from, to) —
            // the planner emits one barrier per prior writer, but for layout
            // purposes only the LAST writer's state matters (earlier writers
            // are ordered transitively through the WAW barriers between the
            // writers themselves). GL ignores this and executes `Barriers`;
            // Vulkan lowers each entry to a VkImageMemoryBarrier2 /
            // VkBufferMemoryBarrier2 batched into one vkCmdPipelineBarrier2.
            // Name-keyed on purpose: physical handles change per frame under
            // transient pooling, so handle resolution happens at execute
            // time (RGCommandContext), never at plan-bake time.
            TArray64<ResourceTransition> Transitions; ///< for MemoryBarrier commands

            // Self-contained batch-boundary metadata so
            // backends can map waits/signals/resource ownership transitions
            // directly from GetSubmissionPlan() without side-channel queries.
            TArray64<FString> WaitNodes;                       ///< for BatchBegin commands
            TArray64<FString> SignalNodes;                     ///< for BatchEnd commands
            TArray64<BatchResourceDependency> InputResources;  ///< for BatchBegin commands
            TArray64<BatchResourceDependency> OutputResources; ///< for BatchEnd commands

            // For FenceWait/FenceSignal: one record per graph dependency edge.
            // The executor instantiates a timeline fence/value pair only when
            // the active backend can split the recording into submissions.
            TArray64<FenceEdge> FenceEdges;
        };

        // Build the submission-plan IR for the current frame.
        // Integrates barrier plan with async-compute batch boundaries
        // into a single linearised command stream.
        // Must be called AFTER Execute() so that barrier planning and
        // compute-hoist have already run.
        [[nodiscard]] TArray64<SubmissionCommand> GetSubmissionPlan() const;

        // Derive all resource transition records from the current barrier plan
        // and access declarations. Returns an empty vector when no barriers are
        // planned (no declared reads/writes or passes not yet executed).
        // Must be called AFTER Execute() or after BuildFrameGraph() +
        // ComputeBarrierPlan() have run so that m_PlannedBarriers and
        // m_PassAccessDeclarations are populated.
        [[nodiscard]] TArray64<ResourceTransition> GetResourceTransitions() const;

        // ADR 0011 §1.5: resolve name-keyed transition records into
        // the handle-keyed RHI::Barrier form the facade's IssueBarrierBatch
        // takes. Runs at EXECUTE time, never at plan-bake time — transient
        // physicals change per frame under pooling, so a baked handle would
        // be exactly the stale-pool-read archetype
        // (render-graph-transient-aliasing.md). Version-aliased names resolve
        // to their source physical; a framebuffer resource fans out to one
        // barrier per attachment; entries that cannot answer in the identity
        // currency (native-only imports) are skipped — the GL flags path
        // still covers them, and a Vulkan graph must import by handle.
        // Range.Aspect stays at its default: the backend derives the real
        // aspect mask from the image's own format, which it knows
        // authoritatively; the field is only meaningful for a declared
        // aspect-split transition, which no pass performs today.
        [[nodiscard]] TArray64<RHI::Barrier> ResolveTransitionsToBarriers(std::span<const ResourceTransition> transitions) const;

        // -------------------------------------------------------------------
        // Unified resource lifetime records
        // -------------------------------------------------------------------
        // One record per registered resource giving its full first-write /
        // last-read extent in pass-execution order.  Covers ALL resource kinds
        // (transient, imported, history, extracted) so that an explicit-barrier
        // backend (Vulkan / DX12) can schedule image-layout transitions and
        // memory acquire/release without additional bookkeeping.
        //
        //   IsImported  — resource entered via ImportTexture / ImportFramebuffer /
        //                 ImportBuffer; initial layout is driver-defined.
        //   IsExtracted — ExtractTexture / ExtractFramebuffer was called; the
        //                 backend must keep the resource live after the last pass.
        //   IsHistory   — resource is a temporal-history input (imported from
        //                 the previous frame via ImportHistory / ExtractHistoryTexture).
        //   IsTransient — graph-declared frame-local resource. Pool-allocated
        //                 transients can be freed at LastPassIndex+1;
        //                 externally-backed transients retain caller-owned
        //                 backing.
        //   HasExternalBacking — resolves to caller-supplied frame-local
        //                 backing instead of transient-pool materialization.
        //                 Attachment/mip views inherit this flag from the
        //                 parent resource.
        //
        //   FirstWritePassIndex / LastReadPassIndex are indices into GetExecutionOrder().
        //   When no write is found (import-only) FirstWritePassIndex == UINT32_MAX
        //   and FirstWritePass == "external".  When no read is found (write-only /
        //   extracted) LastReadPassIndex == UINT32_MAX and LastReadPass == "".
        struct ResourceLifetime
        {
            FString ResourceName;
            bool IsImported = false;                                   ///< entered via ImportTexture/ImportFramebuffer/ImportBuffer
            bool IsExtracted = false;                                  ///< has a pending TextureExtract or FramebufferExtract
            bool IsHistory = false;                                    ///< temporal-history resource (ImportHistory)
            bool IsTransient = false;                                  ///< graph-declared frame-local transient (pool-allocated or externally-backed)
            bool HasExternalBacking = false;                           ///< resolves to caller-supplied frame-local backing instead of pool materialization
            u32 FirstWritePassIndex = std::numeric_limits<u32>::max(); ///< index in GetExecutionOrder(); UINT32_MAX when import-only
            u32 LastReadPassIndex = std::numeric_limits<u32>::max();   ///< index in GetExecutionOrder(); UINT32_MAX when write-only
            FString FirstWritePass;                                    ///< name of the first writing pass; "external" when import-only
            FString LastReadPass;                                      ///< name of the last reading pass; "" when no reads declared
            RGWriteUsage FirstWriteUsage = RGWriteUsage::RenderTarget; ///< usage at first write
            RGReadUsage LastReadUsage = RGReadUsage::ShaderSample;     ///< usage at last read
        };

        // Returns one ResourceLifetime per registered resource, ordered to
        // match GetRegisteredResources().  Available after Execute() or after
        // UpdateDependencyGraph() + ComputeBarrierPlan() have run.
        [[nodiscard]] TArray64<ResourceLifetime> GetResourceLifetimes() const;

      private:
        // -------------------------------------------------------------------
        // Backward reachability analysis and pass culling
        // -------------------------------------------------------------------
        // Compute backward reachability from the final pass.
        // Marks all passes that produce resources consumed (directly or
        // indirectly) by the final pass. Passes not marked as reachable
        // will be culled unless they have side effects.
        void ComputeReachability();
        void ComputeBarrierPlan();
        void LogSubmissionPlanIfChanged();
        [[nodiscard]] TArray64<SubmissionCommand> BuildSubmissionPlan(bool sequential) const;
        [[nodiscard]] static MemoryBarrierFlags ResolveProducerBarrierFlags(RGWriteUsage usage);
        [[nodiscard]] static MemoryBarrierFlags ResolveConsumerBarrierFlags(RGReadUsage usage);

        // Check if a pass is marked as reachable (not culled) after the last
        // ComputeReachability() call. Reachability is recalculated in
        // BuildFrameGraph() and Execute().
        [[nodiscard]] bool IsPassReachable(std::string_view passName) const;

      public:
        // --- Draw declarations (issue #1669, PipelineDrawDeclaration.h) ------
        // The specification a draw into this framebuffer resource sees: for an
        // imported framebuffer the object's own, for a graph-owned one the
        // specification the transient pool allocates from its descriptor
        // (BuildFramebufferSpecification, the same call). A renamed version
        // answers for the resource it renames. nullopt for a stale handle or a
        // resource with neither an object nor a descriptor that names formats.
        // Valid from PopulateBlackboard on, so a pass's Setup() can ask.
        [[nodiscard]] std::optional<FramebufferSpecification> DescribeFramebuffer(RGFramebufferHandle handle) const;
        [[nodiscard]] static FramebufferSpecification BuildFramebufferSpecification(const RGResourceDesc& desc,
                                                                                    std::string_view resourceName = {});
        // Appends every draw the passes of the last BuildFrameGraph declared,
        // in execution order. A pass culled for lack of work is included: it
        // declares what it will draw once work arrives.
        void CollectDeclaredDraws(TArray<PipelineDrawDeclaration>& out) const;
        // One pass's declared draws from the last build, or null. Test and
        // debug introspection.
        [[nodiscard]] const TArray64<PipelineDrawDeclaration>* GetDeclaredPassDraws(std::string_view passName) const;
        // Hands the backend this graph's declared draws (RenderCommand::
        // PublishDeclaredDraws, with this graph as the source). Execute() calls
        // it, so every graph that runs is published, a test's or a tool's own
        // included; a renderer calls it earlier, right after its compile, so
        // the requests are made ahead of the frame. An unchanged set costs the
        // backend one lookup.
        void PublishDeclaredDraws();

      private:
        [[nodiscard]] bool IsHistoryTextureResource(std::string_view resourceName) const;
        [[nodiscard]] bool IsImportedResource(std::string_view resourceName) const;
        [[nodiscard]] bool IsTransientResource(std::string_view resourceName) const;
        [[nodiscard]] bool IsExternallyBackedTransientResource(std::string_view resourceName) const;
        [[nodiscard]] bool IsResourceReachableForExtraction(std::string_view resourceName) const;
        // True when `resourceName` is the source of a temporal-history
        // extraction, i.e. it is read AFTER the last pass has executed and its
        // pooled backing must not be aliased away at its last pass access
        // (issue #902).
        [[nodiscard]] bool IsExtractedAfterExecution(std::string_view resourceName) const;
        [[nodiscard]] bool ContainsGraphEntry(std::string_view name) const;
        [[nodiscard]] bool IsGraphEntryAsyncComputeCandidate(std::string_view name) const;
        [[nodiscard]] bool IsGraphEntrySideEffecting(std::string_view name) const;
        [[nodiscard]] RenderGraphPassWorkType GetGraphEntryWorkType(std::string_view name) const;
        [[nodiscard]] RenderGraphHazardValidator::PhysicalAccess ResolvePhysicalAccessForValidation(
            std::string_view name, const RGSubresourceRange& range) const;
        [[nodiscard]] TArray64<Hazard> ValidateResourceHazardsInternal();
        // Out-of-band declaration rules (#1331): registered boundary of the
        // declared kind; writers ordered; every writer before a current-frame
        // reader; every previous-frame reader before a writer.
        void AppendOutOfBandDeclarationHazards(TArray64<Hazard>& hazards) const;
        // Transitive "after depends on before" over m_Dependencies.
        [[nodiscard]] bool DependsOnTransitively(std::string_view after, std::string_view before) const;

        // String interners — see `RGStringInterner` for rationale.
        // `m_ResourceNames` covers texture / framebuffer / buffer / view
        // names; `m_PassNames` covers pass / node names. Kept separate so
        // resource and pass IDs never share an ID space.
        mutable RGStringInterner m_ResourceNames;
        mutable RGStringInterner m_PassNames;

        RGTransparentStringMap<Ref<RenderGraphNode>> m_NodeLookup;
        RGTransparentStringMap<TArray64<FString>> m_Dependencies;         // Execution ordering
        RGTransparentStringMap<TArray64<FString>> m_ExplicitDependencies; // Persistent ordering edges

        TArray64<FString> m_InsertionOrder; // Graph entry names in registration order (stable topo tie-break)
        TArray64<FString> m_ExecutionOrder;
        FString m_FinalPassName;
        bool m_HasExplicitFinalPass = false;
        bool m_DependencyGraphDirty = false;

        // BuildFrameGraph cache: when the caller supplies a fingerprint of the
        // per-frame inputs that drive Setup() output (typically computed in
        // Renderer3D::EndScene from Renderer3DData + pipeline pass state), we
        // skip the Setup loop and all downstream compilation on cache hits.
        u64 m_LastBuildFrameGraphFingerprint = 0u;
        bool m_HasValidBuildFrameGraphCache = false;
        BuildCacheCounters m_BuildCacheCounters;

        // Dynamic Resolution Scaling state.
        // m_PhysicalWidth/Height reflect the last Resize() call (actual GPU allocation).
        // m_RenderScale is in [0.25, 1.0]; the active render viewport is
        // floor(physical * scale). Both reset on the next Resize().
        u32 m_PhysicalWidth = 0;
        u32 m_PhysicalHeight = 0;
        f32 m_RenderScale = 1.0f;
        bool m_RenderScaleHeld = false;

        // Reachability tracking
        RGTransparentStringSet m_ReachablePasses; // Passes that are reachable from final output
        TArray64<FString> m_CulledPasses;         // Passes that were culled in last analysis

        // Barrier planning/execution
        RGTransparentStringMap<TArray64<RGAccessDeclaration>> m_PassAccessDeclarations;
        RGTransparentStringMap<TArray64<RGAccessDeclaration>> m_PassSetupAccessDeclarations;
        RGTransparentStringMap<TArray64<RGFeedbackDeclaration>> m_PassFeedbackDeclarations;
        // Parent framebuffers whose transient lifetime a pass extends via an
        // attachment-view write (RGBuilder::GetDeclaredLifetimeExtensions).
        // Consumed only by RenderGraphTransientPlanner — deliberately kept
        // out of m_PassAccessDeclarations; see the comment in RGBuilder::Write.
        RGTransparentStringMap<TArray64<FString>> m_PassLifetimeExtensions;
        // Out-of-band declarations (#1331). Deliberately NOT folded into
        // m_PassAccessDeclarations: they order and root passes and are
        // validated, but no physical planner (barrier, transient, registry,
        // submission) may see them.
        RGTransparentStringMap<TArray64<RGOutOfBandDeclaration>> m_PassOutOfBandDeclarations;
        // The draws each pass declared in its Setup() (#1669). Like the
        // out-of-band declarations, no physical planner reads them: they are
        // what the pipeline hands the backend to request pipelines from.
        RGTransparentStringMap<TArray64<PipelineDrawDeclaration>> m_PassDrawDeclarations;
        // PublishDeclaredDraws' flattened copy of the above and its digest,
        // rebuilt when a build changed the declarations.
        TArray<PipelineDrawDeclaration> m_PublishedDraws;
        u64 m_PublishedDrawsHash = 0;
        bool m_PublishedDrawsDirty = true;
        bool m_HasPublishedDraws = false;
        void RetirePublishedDraws();
        RGTransparentStringMap<RGOutOfBandBoundary> m_OutOfBandBoundaries;
        RGOutOfBandLedger m_OutOfBandLedger;
        TArray64<FrameEpilogueRead> m_FrameEpilogueReads;
        RGTransparentStringMap<Ref<Framebuffer>> m_FrameEpilogueFramebuffers;
        RGTransparentStringMap<RHI::ResourceHandle> m_FrameEpilogueTextures;
        // Derived edges that only ORDER two passes — a write after a read, a
        // previous-frame read before an in-place rebuild. Reachability ignores
        // them: a later writer must not keep an earlier reader alive.
        std::set<std::pair<std::string, std::string>> m_OrderingOnlyEdges;
        // Levers::RenderGraphReverseTieBreak at the last build; a flip forces
        // a rebuild because it changes the execution order.
        bool m_LastBuildReverseTieBreak = false;
        FString m_LastLoggedOutOfBandLedgerDigest;
        // AppendOutOfBandDeclarationHazards is const; its log-once state is not.
        mutable FString m_LastLoggedOutOfBandDeclarationDigest;
        TArray64<Hazard> m_LastOutOfBandLedgerHazards;
        RGTransparentStringMap<MemoryBarrierFlags> m_PassBarrierFlags;
        TArray64<PlannedBarrier> m_PlannedBarriers;
        TArray64<BuildDiagnostic> m_BuildDiagnostics;
        TArray64<BarrierDiagnostic> m_BarrierDiagnostics;
        TArray64<ExecutionTiming> m_LastExecutionTimings;
        mutable TArray64<ResolveFailure> m_ResolveFailures;
        bool m_RuntimeBarrierExecutionEnabled = true;
        bool m_RuntimeTransientMaterializationEnabled = false;
        u32 m_TransientPoolMaxBucketSize = 2u;

        // Keyed post-pass listeners, fired in registration order (see
        // AddPostPassHook). A small vector — at most a couple of debug tools.
        TDoubleLinkedList<std::pair<FString, PostPassHook>> m_PostPassHooks;
        PassEntryPublication m_PassEntryPublication = nullptr;
        BatchEventCallback m_BatchEventHook;

        // Execution-ready cache — rebuilt when m_DependencyGraphDirty is set.
        // The compiled submission plan is the only execution IR used by Execute().
        TArray64<SubmissionCommand> m_CachedSubmissionPlan; ///< IR cached after barrier planning
        bool m_CachedSubmissionPlanSequential = false;      ///< cache key for OLO_RENDERGRAPH_SEQUENTIAL
        FString m_LastLoggedSubmissionPlanDigest;
        FString m_LastLoggedCulledPassDigest;
        FString m_LastLoggedBuildDiagnosticDigest;

        RGTransparentStringMap<RGResourceDesc> m_ImportedResources;

        mutable bool m_ResourceRegistryDirty = true;
        mutable RGTransparentStringMap<ResourceInfo> m_ResourceRegistry;
        mutable TArray64<ResourceInfo> m_RegisteredResources;
        mutable TArray64<Hazard> m_ResourceRegistryDiagnostics;
        // Transparent string maps so `find(string_view)` is allocation-free.
        // Keys stay as `std::string` (callers still create the entries via
        // `string`, and the templated `RenderGraphHandleAllocator` operates
        // on the string key directly), but reads avoid the per-call
        // temporary-string round trip that was the actual hot-path cost.
        mutable RGTransparentStringMap<RGTextureHandle> m_TextureHandlesByName;
        mutable RGTransparentStringMap<RGBufferHandle> m_BufferHandlesByName;
        mutable RGTransparentStringMap<RGFramebufferHandle> m_FramebufferHandlesByName;
        mutable RGTransparentStringMap<RGTextureHandle> m_LatestTextureHandlesByBaseName;
        mutable RGTransparentStringMap<RGBufferHandle> m_LatestBufferHandlesByBaseName;
        mutable RGTransparentStringMap<RGFramebufferHandle> m_LatestFramebufferHandlesByBaseName;
        // Base-name aliases: alias name -> target base name. Resolved by
        // GetTextureHandle / GetFramebufferHandle through the latest-version
        // maps, so callers reading by the alias name pick up whichever
        // pass produced the latest output for the active configuration.
        // Interned aliasName ID -> interned targetBaseName ID. Both sides
        // hit the resource interner; lookups are O(1) u32 compares.
        std::unordered_map<u32, u32> m_TextureBaseNameAliases;
        std::unordered_map<u32, u32> m_FramebufferBaseNameAliases;
        mutable RGTransparentStringMap<RGResourceDesc> m_TextureViewResourceDescs;

        enum class FramebufferAttachmentViewKind : u8
        {
            Color,
            Depth,
        };

        enum class TextureViewKind : u8
        {
            FramebufferColorAttachment,
            FramebufferDepthAttachment,
            TextureMip,
            TextureArrayLayer,
            TextureCubeFace,
            TextureMultisampleResolve,
        };

        struct TextureViewDefinition
        {
            FString ParentResource;
            FString BackingResource;
            TextureViewKind Kind = TextureViewKind::FramebufferColorAttachment;
            u32 AttachmentIndex = 0;
            RGSubresourceRange ParentRange = RGSubresourceRange::Full();
        };
        mutable RGTransparentStringMap<TextureViewDefinition> m_TextureViewDefinitions;

        struct HandleSlot
        {
            u32 Generation = 1;
            bool Alive = false;
            FString Name;
            bool IsPlaceholder = false;
            mutable bool PlaceholderWarnedThisFrame = false;
            FString PlaceholderReason;
        };
        friend struct TIsTriviallyRelocatable<HandleSlot>;
        mutable TArray64<HandleSlot> m_TextureHandleSlots;
        mutable TArray64<HandleSlot> m_BufferHandleSlots;
        mutable TArray64<HandleSlot> m_FramebufferHandleSlots;
        mutable TArray64<u32> m_FreeTextureHandleIndices;
        mutable TArray64<u32> m_FreeBufferHandleIndices;
        mutable TArray64<u32> m_FreeFramebufferHandleIndices;

        // -------------------------------------------------------------------
        // Physical resource storage (parallel to handle slots)
        // -------------------------------------------------------------------
        struct PhysicalTexture
        {
            // For an IMPORTED entry, TextureID and Handle are ALTERNATIVES and
            // exactly one is set (issue #691).
            //
            // They cannot drift, because neither can be derived from the other:
            // `native -> handle` is unrecoverable (a driver name does not
            // identify a registry slot), and `handle -> native` is a resolution
            // that may only happen inside Platform/<Backend>/ — RenderGraph
            // lives in Renderer/, so it cannot perform it. An imported entry
            // therefore carries whichever currency its importer had, and callers
            // read through the matching accessor: ResolveTexture for the native
            // form, ResolveTextureHandle for the identity form.
            //
            // A TRANSIENT entry sets BOTH, and that is not a loosening of the
            // rule above but a case the rule never covered (slice 7). The
            // exclusivity exists because an importer only ever HAS one currency.
            // The transient planner is not an importer: it holds the pool's
            // Ref<Texture2D> itself, so it has both in hand and they provably
            // name the same object — it reads them off one pointer, in one
            // statement. Nothing is derived, so nothing can drift.
            //
            // This is what unblocks the copy sites whose OTHER operand is a
            // transient (SSAO's blur output, SceneRenderPass's depth/normal/
            // velocity exports, GPUDrivenOcclusion's re-exports). Those were
            // recorded as "blocked on the transient pool"; the pool was never
            // the problem — this struct's contract was.
            //
            // Migration still proceeds PER RESOURCE for imports: a resource's
            // creator -> import -> resolve -> bind chain moves together. The
            // final slice deletes the native field once every chain has moved.
            u32 TextureID = 0;
            RHI::ResourceHandle Handle;
            bool IsHistory = false;

            // "This entry can answer in the identity currency." True for a
            // handle-import AND for a transient; false only for a native import
            // whose chain has not migrated yet.
            [[nodiscard]] bool IsMigrated() const
            {
                return Handle.IsValid();
            }
        };
        struct PhysicalFramebuffer
        {
            Ref<Framebuffer> FB;
        };
        friend struct TIsTriviallyRelocatable<PhysicalFramebuffer>;
        struct PhysicalBuffer
        {
            u32 BufferID = 0;
            // The identity currency, set alongside BufferID wherever
            // the graph itself does the setting (transient materialization —
            // the planner holds the pooled Ref and reads both off one
            // pointer, same contract as PhysicalTexture). A native-only
            // import keeps a null handle and is skipped by
            // ResolveTransitionsToBarriers until its chain migrates.
            RHI::ResourceHandle Handle;
        };

        // Parallel arrays — index by handle.Index (same slot system as HandleSlots).
        // Grown alongside m_TextureHandleSlots / m_FramebufferHandleSlots / m_BufferHandleSlots.
        mutable TArray64<PhysicalTexture> m_PhysicalTextures;
        mutable TArray64<PhysicalFramebuffer> m_PhysicalFramebuffers;
        mutable TArray64<PhysicalBuffer> m_PhysicalBuffers;

        // -------------------------------------------------------------------
        // Extraction queue
        // -------------------------------------------------------------------
        struct TextureExtract
        {
            RGTextureHandle Handle;
            std::function<void(u32)> Callback;
        };
        struct ExternalTextureSinkKey
        {
            FString SourceResource;
            u32 ColorAttachmentIndex = 0;

            auto operator==(const ExternalTextureSinkKey&) const -> bool = default;
        };
        struct ExternalTextureSinkKeyHash
        {
            [[nodiscard]] auto operator()(const ExternalTextureSinkKey& key) const noexcept -> sizet
            {
                sizet seed = std::hash<FString>{}(key.SourceResource);
                seed ^= static_cast<sizet>(key.ColorAttachmentIndex) + 0x9e3779b9u + (seed << 6u) + (seed >> 2u);
                return seed;
            }
        };
        struct ExternalTextureSink
        {
            RHI::ResourceHandle Texture{};
            u32 Width = 0;
            u32 Height = 0;
            bool* ValidFlag = nullptr;
        };
        struct HistoryTextureExtract
        {
            enum class SourceKind : u8
            {
                Texture,
                Framebuffer,
            };

            FString HistoryResource;
            SourceKind Kind = SourceKind::Texture;
            RGTextureHandle SourceTextureHandle;
            RGFramebufferHandle SourceFramebufferHandle;
            u32 ColorAttachmentIndex = 0;
            std::function<void(u32)> Callback;
        };
        struct HistoryTextureSink
        {
            RHI::ResourceHandle Texture{};
            u32 Width = 0;
            u32 Height = 0;
            bool* ValidFlag = nullptr;
            TemporalHistoryToken Token{};
        };
        struct FramebufferExtract
        {
            RGFramebufferHandle Handle;
            std::function<void(Ref<Framebuffer>)> Callback;
        };
        TDoubleLinkedList<TextureExtract> m_TextureExtracts;
        TArray64<ExternalTextureSinkContract> m_ExternalTextureSinkContracts;
        TDoubleLinkedList<HistoryTextureExtract> m_HistoryTextureExtracts;
        TDoubleLinkedList<FramebufferExtract> m_FramebufferExtracts;
        TArray64<TemporalHistoryContract> m_TemporalHistoryContracts;
        std::unordered_map<ExternalTextureSinkKey, ExternalTextureSink, ExternalTextureSinkKeyHash> m_ExternalTextureSinks;
        RGTransparentStringMap<HistoryTextureSink> m_HistoryTextureSinks;
        TemporalHistoryRegistry m_TemporalHistoryRegistry;
        // Interned resource-name IDs (via m_ResourceNames) of transient
        // resources that were imported with explicit external backing. Set
        // membership replaces the previous string-keyed sets, eliminating
        // per-lookup string construction in the hot frame-build path.
        std::unordered_set<u32> m_ExternallyBackedTransientTextures;
        std::unordered_set<u32> m_ExternallyBackedTransientFramebuffers;

        // -------------------------------------------------------------------
        // Frame blackboard
        // -------------------------------------------------------------------
        FrameBlackboard m_Blackboard;

        // Monotonic counter bumped every time the topology (and with it the
        // blackboard / imported-resource maps) is wiped via ResetTopology() or
        // the full Reset(). External per-frame caches keyed off blackboard
        // contents (e.g. RenderPipeline's blackboard-populate fingerprint) hash
        // this so a reconfigure that leaves every other hashed input identical
        // still forces a repopulate — see issue #530. Never reset; wraps
        // harmlessly at u64.
        // Drawn from one process-wide counter (issue #1333), not counted per
        // graph: a pipeline cache keyed on the generation must never see a new
        // or recreated graph report the value an earlier graph already used,
        // which a per-instance counter starting from 0 does by construction.
        [[nodiscard]] static u64 NextTopologyGeneration();
        u64 m_TopologyGeneration = NextTopologyGeneration();
        // -------------------------------------------------------------------
        // Transient resource pool
        // -------------------------------------------------------------------
        TransientPool m_TransientPool;
        bool m_TransientPoolClearRequested = false;

        // -------------------------------------------------------------------
        // Graph-native execution metadata
        // -------------------------------------------------------------------
        FrameBuildStats m_LastBuildStats;

        // Allocate or recycle a texture handle slot and record the physical
        // resource. Called by ImportTexture / ImportHistory.
        // Shared implementation behind ImportTexture / ImportTextureHandle.
        RGTextureHandle ImportTextureCommon(std::string_view name, u32 textureID,
                                            RHI::ResourceHandle identity, const RGResourceDesc& desc);
        RGTextureHandle AllocateTextureHandle(std::string_view name, u32 textureID, bool isHistory, bool isPlaceholder = false, std::string_view placeholderReason = "", RHI::ResourceHandle identity = {});
        RGFramebufferHandle AllocateFramebufferHandle(std::string_view name, const Ref<Framebuffer>& fb, bool isPlaceholder = false, std::string_view placeholderReason = "");
        RGBufferHandle AllocateBufferHandle(std::string_view name, u32 bufferID, bool isPlaceholder = false, std::string_view placeholderReason = "", RHI::ResourceHandle identity = {});
        [[nodiscard]] RGTextureHandle CreateVersionedTextureHandle(RGTextureHandle sourceHandle,
                                                                   std::string_view versionedName,
                                                                   std::string_view ownerPassName);
        [[nodiscard]] RGFramebufferHandle CreateVersionedFramebufferHandle(RGFramebufferHandle sourceHandle,
                                                                           std::string_view versionedName,
                                                                           std::string_view ownerPassName);
        [[nodiscard]] RGBufferHandle CreateVersionedBufferHandle(RGBufferHandle sourceHandle,
                                                                 std::string_view versionedName,
                                                                 std::string_view ownerPassName);
        [[nodiscard]] RGResourceDesc BuildVersionedResourceDesc(std::string_view sourceResource,
                                                                RGResourceHandle::Kind fallbackKind,
                                                                std::string_view versionedName) const;

        void EnsureResourceRegistryBuilt() const;
        void RebuildTransientPlan();
        void MaterializeTransientResources();

        [[nodiscard]] static FString BuildTransientAliasGroup(const RGResourceDesc& desc);
        [[nodiscard]] static u64 EstimateTransientBytes(const RGResourceDesc& desc);
        [[nodiscard]] static bool IsTransientDescriptorAllocatable(const RGResourceDesc& desc);
        [[nodiscard]] static std::string_view GetTransientDescriptorSkipReason(const RGResourceDesc& desc);

      public:
        // Format-conversion helpers exposed publicly so the extracted
        // RenderGraphTransientPlanner module can consume them
        // without needing friend access into the graph's private region.
        [[nodiscard]] static ImageFormat ToImageFormat(RGResourceFormat format);
        [[nodiscard]] static FramebufferTextureFormat ToFramebufferFormat(RGResourceFormat format);

      private:
        void DeclareExternalTextureSink(std::string_view sourceResource,
                                        u32 colorAttachmentIndex = 0);
        void RefreshExternalTextureSinkContracts();
        void DeclareHistoryTextureExtraction(std::string_view historyResource,
                                             std::string_view sourceResource,
                                             TemporalHistoryContract::SourceKind kind = TemporalHistoryContract::SourceKind::Texture,
                                             u32 colorAttachmentIndex = 0);
        void RefreshTemporalHistoryContracts();
        [[nodiscard]] bool HasHistoryTextureSink(std::string_view historyResource) const;

        RGTransparentStringMap<RGResourceDesc> m_TransientResourceDescs;
        TArray64<TransientPlanEntry> m_TransientPlan;
        RGTransparentStringMap<FString> m_ExplicitVersionProducers;

        // WriteNewVersion bookkeeping: versioned resource name → the source
        // resource it renames ("SceneColor@GPUDrivenOcclusionPass" →
        // "SceneColor"). A version handle is a dependency-tracking RENAME of
        // the same physical resource (RMW), so Resolve*() follows this chain
        // to the source's physical instead of reading the version's own
        // physical slot, and the transient planner folds a version's accesses
        // into the source's lifetime instead of allocating a separate backing.
        // Before this map existed, every WriteNewVersion materialized an
        // orphan pool object: passes that rendered via the base handle while
        // consumers read through the version (the SceneColor RMW seam) made
        // those consumers sample whatever stale pool content the orphan
        // happened to receive — invisible in steady state (LIFO reuse handed
        // it last frame's real texture) but one frame of garbage squares on
        // every transient-plan rebuild (issue: black squares over water).
        RGTransparentStringMap<FString> m_VersionAliasTargets;

        // Tracks the most recent pass that wrote each resource (by base name).
        // Populated incrementally during BuildFrameGraph's Setup loop so a
        // pass's Setup can ask "who wrote SceneColor last?" and emit an
        // explicit DependsOnPass edge for read-modify-write chains without
        // every modifier needing a typed pass-pointer setter wired by the
        // pipeline builder. Cleared at the start of every BuildFrameGraph.
        RGTransparentStringMap<FString> m_LastWriterPassNameByResource;

        // Nodes a ResetTopology removed, held until the next Execute releases the pooled
        // references of the ones the new topology did not re-register (#1342).
        TArray<Ref<RenderGraphNode>> m_DepartedNodes;
        void ReleaseDepartedNodeFramebuffers(const std::function<bool(const Framebuffer*)>& isStale);

        // LAST member on purpose: destroyed first, so the reporter is unregistered
        // before anything it reads is torn down (#1342).
        RendererMemoryReporterHandle m_MemoryReporter;
    };
    // The framebuffer record owns only an audited Ref, with no self-relative state.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::PhysicalFramebuffer>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(RenderGraph::PhysicalFramebuffer::FB)>;
    };
    // Heap-owned strings and scalar generation/validity state have no address-relative members.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::HandleSlot>
    {
        using Slot = RenderGraph::HandleSlot;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Slot::Generation)> &&
                                      TIsTriviallyRelocatable_V<decltype(Slot::Alive)> &&
                                      TIsTriviallyRelocatable_V<decltype(Slot::Name)> &&
                                      TIsTriviallyRelocatable_V<decltype(Slot::IsPlaceholder)> &&
                                      TIsTriviallyRelocatable_V<decltype(Slot::PlaceholderWarnedThisFrame)> &&
                                      TIsTriviallyRelocatable_V<decltype(Slot::PlaceholderReason)>;
    };
    // Owned strings/arrays and scalar handles contain no pointers into the record.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::Hazard>
    {
        using Record = RenderGraph::Hazard;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::Kind)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Resource)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Producer)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Consumer)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Message)>;
    };
    // Owned strings/arrays and scalar handles contain no pointers into the record.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::ResourceInfo>
    {
        using Record = RenderGraph::ResourceInfo;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::Name)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Desc)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::HasExternalBacking)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::TextureHandle)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::BufferHandle)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::FramebufferHandle)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Producers)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Consumers)>;
    };
    // Heap-owned strings and value fields are independent of this record address.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::BuildDiagnostic>
    {
        using Record = RenderGraph::BuildDiagnostic;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::Kind)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Resource)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::CurrentBeforePass)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::CurrentAfterPass)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::AlternateBeforePass)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::AlternateAfterPass)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Message)>;
    };
    // Heap-owned strings and value fields are independent of this record address.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::PlannedBarrier>
    {
        using Record = RenderGraph::PlannedBarrier;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::BeforePass)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Resource)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Flags)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Range)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::ToAccess)>;
    };
    // Heap-owned strings and value fields are independent of this record address.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::BarrierDiagnostic>
    {
        using Record = RenderGraph::BarrierDiagnostic;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::Kind)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::PassName)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Resource)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Message)>;
    };
    // Heap-owned strings and value fields are independent of this record address.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::ExecutionTiming>
    {
        using Record = RenderGraph::ExecutionTiming;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::NodeName)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::CpuMs)>;
    };
    // Heap-owned strings and value fields are independent of this record address.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::ResolveFailure>
    {
        using Record = RenderGraph::ResolveFailure;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::PassName)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Reason)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Count)>;
    };
    // Owned heap containers, scalar metadata, and borrowed external pointers relocate together.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::ConnectionInfo>
    {
        using Record = RenderGraph::ConnectionInfo;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::OutputPass)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::InputPass)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::AttachmentIndex)>;
    };
    // Owned heap containers, scalar metadata, and borrowed external pointers relocate together.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::NodeSubmissionInfo>
    {
        using Record = RenderGraph::NodeSubmissionInfo;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::NodeName)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::DeclaresResources)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::WorkType)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::AsyncComputeCandidate)>;
    };
    // Owned heap containers, scalar metadata, and borrowed external pointers relocate together.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::ExternalTextureSinkContract>
    {
        using Record = RenderGraph::ExternalTextureSinkContract;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::SourceResource)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::SourceKind)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::ColorAttachmentIndex)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::SourceReachable)>;
    };
    // Owned heap containers, scalar metadata, and borrowed external pointers relocate together.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::TemporalHistoryContract>
    {
        using Record = RenderGraph::TemporalHistoryContract;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::HistoryResource)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::SourceResource)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Kind)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::ColorAttachmentIndex)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::HistoryImported)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::SourceReachable)>;
    };
    // Owned heap containers, scalar metadata, and borrowed external pointers relocate together.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::TransientPlanEntry>
    {
        using Record = RenderGraph::TransientPlanEntry;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::Resource)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Kind)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::FirstPassIndex)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::LastPassIndex)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::FirstPass)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::LastPass)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::AliasGroup)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::AliasSlot)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::EstimatedBytes)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Reachable)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::WillAllocate)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::SkipReason)>;
    };
    // Owned heap containers, scalar metadata, and borrowed external pointers relocate together.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::BatchResourceDependency>
    {
        using Record = RenderGraph::BatchResourceDependency;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::ResourceName)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::ExternalNode)>;
    };
    // Owned heap containers, scalar metadata, and borrowed external pointers relocate together.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::AsyncComputeBatch>
    {
        using Record = RenderGraph::AsyncComputeBatch;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::ComputeNodes)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::WaitNodes)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::SignalNodes)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Lane)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::InputResources)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::OutputResources)>;
    };
    // Owned heap containers, scalar metadata, and borrowed external pointers relocate together.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::ResourceTransition>
    {
        using Record = RenderGraph::ResourceTransition;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::ResourceName)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::ProducerPass)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::ConsumerPass)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::FromAccess)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::ToAccess)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Flags)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Range)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::ReadWhileAttached)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::IsCrossLane)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::ProducerLane)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::ConsumerLane)>;
    };
    // Owned heap containers, scalar metadata, and borrowed external pointers relocate together.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::FenceEdge>
    {
        using Record = RenderGraph::FenceEdge;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::Index)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::ProducerPass)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::ConsumerPass)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::ProducerLane)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::ConsumerLane)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Resources)>;
    };
    // Owned heap containers, scalar metadata, and borrowed external pointers relocate together.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::SubmissionCommand>
    {
        using Record = RenderGraph::SubmissionCommand;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::CommandKind)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::NodeName)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::NodePointer)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Barriers)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::BatchIndex)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::WorkType)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Lane)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RecordingGroup)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RecordingLane)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Transitions)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::WaitNodes)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::SignalNodes)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::InputResources)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::OutputResources)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::FenceEdges)>;
    };
    // Owned heap containers, scalar metadata, and borrowed external pointers relocate together.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::ResourceLifetime>
    {
        using Record = RenderGraph::ResourceLifetime;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::ResourceName)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::IsImported)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::IsExtracted)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::IsHistory)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::IsTransient)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::HasExternalBacking)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::FirstWritePassIndex)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::LastReadPassIndex)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::FirstWritePass)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::LastReadPass)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::FirstWriteUsage)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::LastReadUsage)>;
    };
    // Two owned names.
    template<>
    struct TIsTriviallyRelocatable<RenderGraph::FrameEpilogueRead>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(RenderGraph::FrameEpilogueRead::Resource)> &&
                                      TIsTriviallyRelocatable_V<decltype(RenderGraph::FrameEpilogueRead::Consumer)>;
    };
} // namespace OloEngine
