#include "OloEnginePCH.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Renderer/RenderGraph.h"
#include "OloEngine/Core/Environment.h"

#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Debug/RendererMemoryFormat.h"
#include "OloEngine/Renderer/Debug/RenderTargetCopyLedger.h"
#include "OloEngine/Renderer/RenderGraphBarrierPlanner.h"
#include "OloEngine/Renderer/RenderGraphHandleAllocator.h"
#include "OloEngine/Renderer/RenderGraphHazardValidator.h"
#include "OloEngine/Renderer/RenderGraphPlanExecutor.h"
#include "OloEngine/Renderer/RenderGraphReachability.h"
#include "OloEngine/Renderer/RenderGraphResourceRegistry.h"
#include "OloEngine/Renderer/RenderGraphSubmissionPlan.h"
#include "OloEngine/Renderer/RenderGraphTransientPlanner.h"
#include "OloEngine/Renderer/RGCommandContext.h"
#include "OloEngine/Renderer/RHI/RHIDescriptorHeap.h"
#include "OloEngine/Renderer/RHI/RHIResourceRegistry.h"
#include "OloEngine/Renderer/StorageBuffer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <limits>
#include <mutex>
#include <tuple>
#include <unordered_set>

namespace OloEngine
{
    namespace
    {
        // Cap on how far the Resolve* helpers will follow a WriteNewVersion
        // rename chain through m_VersionAliasTargets. Real chains are a single
        // hop; the cap exists purely so a malformed (cyclic) map degrades to a
        // failed resolve instead of blowing the stack. Kept equal to
        // RenderGraphTransientPlanner's canonicalResourceName guard.
        constexpr u32 kMaxVersionAliasDepth = 16u;

        [[nodiscard]] TemporalHistoryBackend CurrentTemporalHistoryBackend()
        {
            switch (RendererAPI::GetAPI())
            {
                case RendererAPI::API::OpenGL:
                    return TemporalHistoryBackend::OpenGL;
                case RendererAPI::API::Vulkan:
                    return TemporalHistoryBackend::Vulkan;
                default:
                    return TemporalHistoryBackend::Unknown;
            }
        }

        [[nodiscard]] RGResourceFormat ToRGHistoryFormat(ImageFormat format)
        {
            switch (format)
            {
                case ImageFormat::R8:
                    return RGResourceFormat::R8UNorm;
                case ImageFormat::R32F:
                    return RGResourceFormat::R32Float;
                case ImageFormat::RG16F:
                    return RGResourceFormat::RG16Float;
                case ImageFormat::RGBA8:
                    return RGResourceFormat::RGBA8UNorm;
                case ImageFormat::RGBA16F:
                    return RGResourceFormat::RGBA16Float;
                case ImageFormat::RGBA32F:
                    return RGResourceFormat::RGBA32Float;
                case ImageFormat::DEPTH24STENCIL8:
                    return RGResourceFormat::Depth24Stencil8;
                case ImageFormat::R32I:
                    return RGResourceFormat::R32Int;
                default:
                    return RGResourceFormat::Unknown;
            }
        }

        template<typename TEntry>
        void SynchronizeGraphEntryLifecycle(Ref<TEntry> entry, const u32 physicalWidth, const u32 physicalHeight, const f32 renderScale)
        {
            if (!entry || physicalWidth == 0 || physicalHeight == 0)
                return;

            entry->ResizeFramebuffer(physicalWidth, physicalHeight);

            if (renderScale >= 1.0f)
            {
                entry->ApplyRenderViewport(0u, 0u);
                return;
            }

            const auto renderW = static_cast<u32>(glm::floor(static_cast<f32>(physicalWidth) * renderScale));
            const auto renderH = static_cast<u32>(glm::floor(static_cast<f32>(physicalHeight) * renderScale));
            entry->ApplyRenderViewport(renderW, renderH);
        }

        // Transient-corruption debug instruments (the transient black-square
        // artifact hunt). OLO_RG_POISON_TRANSIENTS=1 clears every pool-acquired
        // transient texture / color attachment to a per-resource hue at
        // materialize time, so any texel that reaches a consumer without being
        // written *this frame* is unmistakable (a poison hue = stale/unwritten
        // pool content, black = something actively wrote black mid-frame).
        // OLO_RG_DISABLE_ALIASING=1 gives every transient resource its own
        // physical backing (no alias-slot sharing, WillAllocate=false entries
        // acquire too) — if an artifact disappears under this switch, the
        // transient planner's lifetime analysis let two live resources share
        // one GPU object.
        //
        // Both are RUNTIME-settable as of issue #607 (olo_render_debug_set): the
        // env var only seeds the initial value on first read, after which the
        // live flags own it. They were `static const bool` latches before, which
        // meant an editor restart per flip — the wrong ergonomics for a probe
        // whose whole value is being usable against a running editor.
        // The seed-once + relaxed-atomic + setter-seeds-first machinery these
        // two flags needed now lives in Core/DebugLevers.h, which generalises
        // it for every lever. The ordering argument that made it necessary is
        // unchanged and worth keeping visible: reads reach here from an httplib
        // worker (GetTransientDebugFlags) as well as the render thread, so a
        // plain check-then-seed could let a reader still inside the environment
        // reads overwrite a concurrent setter's stores with the environment
        // defaults — silently losing the flip.
        bool IsTransientPoisonEnabled()
        {
            return Levers::PoisonTransients();
        }

        bool IsTransientAliasingDisabled()
        {
            return Levers::DisableTransientAliasing();
        }

        // OLO_RG_BLACKSQUARE_HUNT=1 — per-pass output readback scan for the
        // one-frame solid-black square artifact. After EVERY executed pass,
        // read back the pass target's color attachment 0 and log each pass
        // whose output contains a >=64x64 px solid-black block. The first
        // pass logged in a frame is the one that painted the square into the
        // chain (its own draw, or a corrupt sampled source). Heavy (full-res
        // readback per pass); debug hunts only.
        bool IsBlackSquareHuntEnabled()
        {
            return Levers::BlackSquareHunt();
        }

        void HuntBlackSquares(std::string_view passName, const Ref<Framebuffer>& target,
                              const char* watchLabel = nullptr)
        {
            if (!target)
                return;

            // Only color-capable targets participate (depth-only FBs skip).
            bool hasColor = false;
            for (const auto& attachment : target->GetSpecification().Attachments.Attachments)
            {
                switch (attachment.TextureFormat)
                {
                    case FramebufferTextureFormat::RGBA8:
                    case FramebufferTextureFormat::RGBA16F:
                    case FramebufferTextureFormat::RGBA32F:
                    case FramebufferTextureFormat::RGB16F:
                    case FramebufferTextureFormat::RGB32F:
                        hasColor = true;
                        break;
                    default:
                        break;
                }
                if (hasColor)
                    break;
            }
            if (!hasColor)
                return;

            const RHI::ResourceHandle colorAttachment = target->GetColorAttachmentHandle(0);
            const auto& spec = target->GetSpecification();
            if (!colorAttachment.IsValid() || spec.Width == 0 || spec.Height == 0)
                return;

            const sizet texelCount = static_cast<sizet>(spec.Width) * spec.Height;
            static thread_local std::vector<f32> s_Scratch;
            s_Scratch.resize(texelCount * 4u);
            if (!RenderCommand::ReadTextureSubImage(colorAttachment, 0, 0, 0, 0,
                                                    spec.Width, spec.Height, 1,
                                                    RHI::Format::RGBA32Float,
                                                    s_Scratch.size() * sizeof(f32), s_Scratch.data()))
            {
                return;
            }

            // NaN census first: a single NaN texel in the scene input snowballs
            // through bloom's 13-tap downsample/upsample chain into a ~300px
            // black block (scene + NaN = NaN), so the pass whose output first
            // contains ANY NaN is the true origin even when no 64px block
            // exists yet.
            {
                sizet nanCount = 0;
                sizet firstNaN = static_cast<sizet>(-1);
                for (sizet i = 0; i < s_Scratch.size(); ++i)
                {
                    if (std::isnan(s_Scratch[i]))
                    {
                        ++nanCount;
                        if (firstNaN == static_cast<sizet>(-1))
                            firstNaN = i;
                    }
                }
                if (nanCount > 0)
                {
                    const sizet texel = firstNaN / 4u;
                    OLO_CORE_ERROR("BLACKSQUARE HUNT NAN: after pass '{}' {}FB#{} tex#{} has {} NaN channel value(s), first at texel ({}, {})",
                                   passName,
                                   watchLabel ? watchLabel : "target ",
                                   target->GetRHIHandle(), colorAttachment,
                                   nanCount,
                                   texel % spec.Width, texel / spec.Width);
                }
            }

            // 16x16 block classification: a block is "black" when every texel's
            // max(r,g,b) < 0.02 (HDR daylight scenes never produce a 64px
            // fully-zero region legitimately).
            constexpr u32 kBlock = 16u;
            const u32 blocksX = (spec.Width + kBlock - 1u) / kBlock;
            const u32 blocksY = (spec.Height + kBlock - 1u) / kBlock;
            static thread_local std::vector<u8> s_BlackBlocks;
            s_BlackBlocks.assign(static_cast<sizet>(blocksX) * blocksY, 1u);
            for (u32 y = 0; y < spec.Height; ++y)
            {
                const u32 by = y / kBlock;
                for (u32 x = 0; x < spec.Width; ++x)
                {
                    const sizet idx = (static_cast<sizet>(y) * spec.Width + x) * 4u;
                    const f32 maxChannel = std::max(s_Scratch[idx], std::max(s_Scratch[idx + 1u], s_Scratch[idx + 2u]));
                    if (maxChannel >= 0.02f)
                        s_BlackBlocks[static_cast<sizet>(by) * blocksX + (x / kBlock)] = 0u;
                }
            }

            // Any 4x4 all-black block window (=64x64 px) triggers a report.
            for (u32 by = 0; by + 4u <= blocksY; ++by)
            {
                for (u32 bx = 0; bx + 4u <= blocksX; ++bx)
                {
                    bool allBlack = true;
                    for (u32 dy = 0; dy < 4u && allBlack; ++dy)
                        for (u32 dx = 0; dx < 4u && allBlack; ++dx)
                            allBlack = s_BlackBlocks[static_cast<sizet>(by + dy) * blocksX + (bx + dx)] != 0u;
                    if (allBlack)
                    {
                        OLO_CORE_ERROR("BLACKSQUARE HUNT: after pass '{}' {}FB#{} tex#{} has a >=64px black block at ({}, {}) [{}x{}]",
                                       passName,
                                       watchLabel ? watchLabel : "target ",
                                       target->GetRHIHandle(), colorAttachment,
                                       bx * kBlock, by * kBlock, spec.Width, spec.Height);
                        return; // one report per pass per frame is enough
                    }
                }
            }
        }

        struct PoisonColor
        {
            const char* Name;
            f32 RGBA[4];
        };

        // Maximally distinct hues so a poisoned texel that leaks to the screen
        // identifies (up to palette collisions) WHICH transient resource it
        // came from — the resource→color mapping is logged once per resource.
        constexpr PoisonColor kPoisonPalette[] = {
            { "magenta", { 1.0f, 0.0f, 1.0f, 1.0f } },
            { "red", { 1.0f, 0.0f, 0.0f, 1.0f } },
            { "green", { 0.0f, 1.0f, 0.0f, 1.0f } },
            { "blue", { 0.0f, 0.0f, 1.0f, 1.0f } },
            { "yellow", { 1.0f, 1.0f, 0.0f, 1.0f } },
            { "cyan", { 0.0f, 1.0f, 1.0f, 1.0f } },
            { "orange", { 1.0f, 0.5f, 0.0f, 1.0f } },
            { "purple", { 0.5f, 0.0f, 1.0f, 1.0f } },
            { "spring", { 0.0f, 1.0f, 0.5f, 1.0f } },
            { "pink", { 1.0f, 0.0f, 0.5f, 1.0f } },
            { "lime", { 0.5f, 1.0f, 0.0f, 1.0f } },
            { "azure", { 0.0f, 0.5f, 1.0f, 1.0f } },
        };

        // Pure name -> palette entry. Split out of PoisonColorForResource so the
        // mapping can be reported for EVERY plan entry up front (issue #607's
        // olo_render_debug_set reply) instead of trickling into the log one
        // resource at a time as each is first materialized.
        const PoisonColor& PoisonPaletteEntry(std::string_view resourceName)
        {
            u64 hash = 1469598103934665603ull;
            for (const char c : resourceName)
            {
                hash ^= static_cast<u64>(static_cast<unsigned char>(c));
                hash *= 1099511628211ull;
            }
            return kPoisonPalette[hash % std::size(kPoisonPalette)];
        }

        const PoisonColor& PoisonColorForResource(std::string_view resourceName)
        {
            const auto& color = PoisonPaletteEntry(resourceName);

            static RGTransparentStringSet s_Logged;
            if (s_Logged.insert(std::string(resourceName)).second)
                OLO_CORE_WARN("RG poison map: {} -> {}", resourceName, color.Name);
            return color;
        }

        void PoisonTexture(const Ref<Texture>& texture, const TextureSpecification& spec, const PoisonColor& color)
        {
            if (!texture || !texture->GetRHIHandle().IsValid())
                return;
            // Integer and depth formats take different clear formats and are
            // not implicated in the artifact; skip them.
            if (spec.Format == ImageFormat::R32I || spec.Format == ImageFormat::R32UI ||
                spec.Format == ImageFormat::DEPTH24STENCIL8)
                return;
            const u32 mipLevels = std::max(spec.MipLevels, 1u);
            for (u32 level = 0; level < mipLevels; ++level)
                RenderCommand::ClearTextureFloat(texture->GetRHIHandle(), level,
                                                 glm::vec4(color.RGBA[0], color.RGBA[1], color.RGBA[2], color.RGBA[3]));
        }

        void PoisonBuffer(const Ref<StorageBuffer>& buffer)
        {
            if (!buffer || !buffer->GetRHIHandle().IsValid())
                return;
            // A recognizable huge constant rather than a hue: any consumer
            // reading pool-stale buffer content (exposure/histogram state,
            // indirect-draw args, cluster lists) goes loudly wrong instead of
            // plausibly wrong. NaN would be even louder but risks GPU hangs
            // in indirect-dispatch consumers, so stay finite.
            constexpr f32 kPoisonValue = 1.0e9f;
            RenderCommand::ClearBufferFloat(buffer->GetRHIHandle(), kPoisonValue);
        }

        void PoisonFramebuffer(const Ref<Framebuffer>& framebuffer, const PoisonColor& color)
        {
            if (!framebuffer)
                return;
            u32 colorIndex = 0;
            for (const auto& attachment : framebuffer->GetSpecification().Attachments.Attachments)
            {
                switch (attachment.TextureFormat)
                {
                    case FramebufferTextureFormat::RGBA8:
                    case FramebufferTextureFormat::RGBA16F:
                    case FramebufferTextureFormat::RGBA32F:
                    case FramebufferTextureFormat::RGB16F:
                    case FramebufferTextureFormat::RGB32F:
                    case FramebufferTextureFormat::RG16F:
                    case FramebufferTextureFormat::RG32F:
                    case FramebufferTextureFormat::R32F:
                        RenderCommand::ClearTextureFloat(
                            framebuffer->GetColorAttachmentHandle(colorIndex), 0,
                            glm::vec4(color.RGBA[0], color.RGBA[1], color.RGBA[2], color.RGBA[3]));
                        ++colorIndex;
                        break;
                    case FramebufferTextureFormat::RED_INTEGER:
                        ++colorIndex; // integer attachment — skip the clear, but it still occupies a color slot
                        break;
                    default:
                        break; // depth formats don't consume color attachment slots
                }
            }
        }

        [[nodiscard]] auto HasExplicitVersionQualifier(const std::string_view resourceName) -> bool
        {
            return resourceName.find('@') != std::string_view::npos;
        }

        [[nodiscard]] auto GetVersionLookupBaseName(const std::string_view resourceName) -> std::string_view
        {
            if (const auto versionPos = resourceName.find('@'); versionPos != std::string_view::npos)
                return resourceName.substr(0u, versionPos);

            return resourceName;
        }

        Ref<RenderGraphNode> TryGetGraphEntryNode(
            std::string_view name,
            const RGTransparentStringMap<Ref<RenderGraphNode>>& nodeLookup)
        {
            if (const auto nodeIt = nodeLookup.find(std::string(name)); nodeIt != nodeLookup.end() && nodeIt->second)
                return nodeIt->second;

            return nullptr;
        }

        [[nodiscard]] auto FindPassAccessDeclarations(
            const RGTransparentStringMap<TArray64<RGAccessDeclaration>>& passAccessDeclarations,
            std::string_view passName) -> const TArray64<RGAccessDeclaration>*
        {
            if (const auto accessIt = passAccessDeclarations.find(passName);
                accessIt != passAccessDeclarations.end())
            {
                return &accessIt->second;
            }

            return nullptr;
        }

    } // namespace

    u64 RenderGraph::NextTopologyGeneration()
    {
        static std::atomic<u64> s_NextGeneration{ 1u };
        return s_NextGeneration.fetch_add(1u, std::memory_order_relaxed);
    }

    void RenderGraph::Init(u32 width, u32 height)
    {
        OLO_PROFILE_FUNCTION();
        if (Levers::RenderGraphDiagnostics())
            OLO_CORE_TRACE("Initializing RenderGraph with dimensions: {}x{}", width, height);

        m_PhysicalWidth = width;
        m_PhysicalHeight = height;
        m_RenderScale = 1.0f;
        // Re-registering on a second Init replaces the first registration (#1342).
        m_MemoryReporter = RendererMemoryReporterHandle([this](TArray<MemoryCapacityRow>& rows)
                                                        { AppendMemoryCapacityRows(rows); });

        for (auto& [name, node] : m_NodeLookup)
        {
            node->SetupFramebuffer(width, height);
        }

        m_DependencyGraphDirty = true;
    }

    void RenderGraph::Shutdown()
    {
        OLO_PROFILE_FUNCTION();
        if (Levers::RenderGraphDiagnostics())
            OLO_CORE_TRACE("Shutting down RenderGraph");

        m_MemoryReporter.Reset();
        m_DepartedNodes.Reset(); // the graph is going away; nothing is left to sweep
        m_TransientPool.Clear();
        m_TemporalHistoryRegistry.Clear();

        m_NodeLookup.clear();
        m_Dependencies.clear();
        m_ExplicitDependencies.clear();
        m_InsertionOrder.Reset();
        m_ExecutionOrder.Reset();
        m_FinalPassName.Reset();
        m_HasExplicitFinalPass = false;
        m_ReachablePasses.clear();
        m_CulledPasses.Reset();
        m_LastBuildStats = {};
        m_PassAccessDeclarations.clear();
        m_PassSetupAccessDeclarations.clear();
        m_PassFeedbackDeclarations.clear();
        m_PassLifetimeExtensions.clear();
        // Out-of-band state (#1331): the epilogue objects are pooled
        // framebuffers that must not outlive the pool, and stale declarations
        // must not reach the schedule export or the validator.
        m_PassOutOfBandDeclarations.clear();
        m_PassDrawDeclarations.clear(); // they hold the passes' shaders
        RetirePublishedDraws();
        m_OrderingOnlyEdges.clear();
        m_FrameEpilogueFramebuffers.clear();
        m_FrameEpilogueTextures.clear();
        m_FrameEpilogueReads.Reset();
        m_PassBarrierFlags.clear();
        m_PlannedBarriers.Reset();
        m_BuildDiagnostics.Reset();
        m_BarrierDiagnostics.Reset();
        m_LastExecutionTimings.Reset();
        m_ResolveFailures.Reset();
        m_CachedSubmissionPlan.Reset();
        m_LastLoggedSubmissionPlanDigest.Reset();
        m_LastLoggedCulledPassDigest.Reset();
        m_LastLoggedBuildDiagnosticDigest.Reset();
        m_ImportedResources.clear();
        m_ResourceRegistry.clear();
        m_RegisteredResources.Reset();
        m_ResourceRegistryDiagnostics.Reset();
        m_TextureHandlesByName.clear();
        m_LatestTextureHandlesByBaseName.clear();
        m_TextureViewResourceDescs.clear();
        m_TextureViewDefinitions.clear();
        m_VersionAliasTargets.clear();
        m_BufferHandlesByName.clear();
        m_LatestBufferHandlesByBaseName.clear();
        m_FramebufferHandlesByName.clear();
        m_LatestFramebufferHandlesByBaseName.clear();
        m_TextureHandleSlots.Reset();
        m_BufferHandleSlots.Reset();
        m_FramebufferHandleSlots.Reset();
        m_FreeTextureHandleIndices.Reset();
        m_FreeBufferHandleIndices.Reset();
        m_FreeFramebufferHandleIndices.Reset();
        m_PhysicalTextures.Reset();
        m_PhysicalFramebuffers.Reset();
        m_PhysicalBuffers.Reset();
        m_TextureExtracts.Empty();
        m_ExternalTextureSinkContracts.Reset();
        m_HistoryTextureExtracts.Empty();
        m_FramebufferExtracts.Empty();
        m_TemporalHistoryContracts.Reset();
        m_ExternalTextureSinks.clear();
        m_HistoryTextureSinks.clear();
        m_ExternallyBackedTransientTextures.clear();
        m_ExternallyBackedTransientFramebuffers.clear();
        m_Blackboard.Reset();
        m_TransientResourceDescs.clear();
        m_TransientPlan.Reset();
        m_ExplicitVersionProducers.clear();
        m_LastWriterPassNameByResource.clear();
        m_ResourceNames.Clear();
        m_PassNames.Clear();

        // See ResetTopology(): a full teardown also wipes the blackboard, so
        // advance the generation to invalidate external populate caches.
        m_TopologyGeneration = NextTopologyGeneration();

        m_ResourceRegistryDirty = true;
    }

    void RenderGraph::ReleaseDepartedNodeFramebuffers(const std::function<bool(const Framebuffer*)>& isStale)
    {
        for (Ref<RenderGraphNode>& node : m_DepartedNodes)
        {
            // A node the current topology re-registered is released by the per-frame sweep.
            if (node && !m_NodeLookup.contains(node->GetName()))
                node->ReleaseStaleFramebuffers(isStale);
        }
        m_DepartedNodes.Reset();
    }

    void RenderGraph::ResetTopology()
    {
        OLO_PROFILE_FUNCTION();

        // Remember the nodes leaving the graph (#1342). One the new topology does not
        // re-register (a Deferred-only pass after a switch to Forward) never gets another
        // per-frame release, so the next Execute releases its pooled references. Not here:
        // a node that IS re-registered may still read its previous target while the new
        // topology is populated (SceneRenderPass sizes the G-buffer from it).
        for (const auto& [name, node] : m_NodeLookup)
        {
            if (node && !m_DepartedNodes.Contains(node))
                m_DepartedNodes.Add(node);
        }
        m_TransientPool.Clear();

        // Wipe topology bookkeeping but leave graph-entry framebuffers /
        // internal state alone — the nodes themselves are owned externally
        // and will be re-registered by the caller as part of the new topology.
        m_NodeLookup.clear();
        m_Dependencies.clear();
        m_ExplicitDependencies.clear();
        m_InsertionOrder.Reset();
        m_ExecutionOrder.Reset();
        m_FinalPassName.Reset();
        m_HasExplicitFinalPass = false;
        m_ReachablePasses.clear();
        m_CulledPasses.Reset();
        m_LastBuildStats = {};
        m_PassAccessDeclarations.clear();
        m_PassSetupAccessDeclarations.clear();
        m_PassFeedbackDeclarations.clear();
        m_PassLifetimeExtensions.clear();
        // Out-of-band state (#1331): the epilogue objects are pooled
        // framebuffers that must not outlive the pool, and stale declarations
        // must not reach the schedule export or the validator.
        m_PassOutOfBandDeclarations.clear();
        m_PassDrawDeclarations.clear(); // they hold the passes' shaders
        RetirePublishedDraws();
        m_OrderingOnlyEdges.clear();
        m_FrameEpilogueFramebuffers.clear();
        m_FrameEpilogueTextures.clear();
        m_PassBarrierFlags.clear();
        m_PlannedBarriers.Reset();
        m_BuildDiagnostics.Reset();
        m_BarrierDiagnostics.Reset();
        m_LastExecutionTimings.Reset();
        m_ResolveFailures.Reset();
        m_CachedSubmissionPlan.Reset();
        m_LastLoggedSubmissionPlanDigest.Reset();
        m_LastLoggedCulledPassDigest.Reset();
        m_LastLoggedBuildDiagnosticDigest.Reset();
        m_DependencyGraphDirty = true;
        m_ImportedResources.clear();
        m_ResourceRegistry.clear();
        m_RegisteredResources.Reset();
        m_ResourceRegistryDiagnostics.Reset();
        m_TextureHandlesByName.clear();
        m_LatestTextureHandlesByBaseName.clear();
        m_TextureViewResourceDescs.clear();
        m_TextureViewDefinitions.clear();
        m_VersionAliasTargets.clear();
        m_BufferHandlesByName.clear();
        m_LatestBufferHandlesByBaseName.clear();
        m_FramebufferHandlesByName.clear();
        m_LatestFramebufferHandlesByBaseName.clear();

        auto invalidateSlots = [](auto& slots, auto& freeIndices)
        {
            freeIndices.Reset();
            freeIndices.Reserve(static_cast<i64>(static_cast<sizet>(slots.Num())));
            for (u32 i = 0; i < static_cast<u32>(static_cast<sizet>(slots.Num())); ++i)
            {
                auto& slot = slots[i];
                slot.Alive = false;
                slot.Name.Reset();
                // Increment first, then repair a wrap to 0: Generation 0 is
                // the "never allocated" sentinel (IsValid() requires > 0), so
                // an overflow must land on 1, not 0.
                ++slot.Generation;
                if (slot.Generation == 0)
                    slot.Generation = 1;
                freeIndices.Add(i);
            }
        };

        invalidateSlots(m_TextureHandleSlots, m_FreeTextureHandleIndices);
        invalidateSlots(m_BufferHandleSlots, m_FreeBufferHandleIndices);
        invalidateSlots(m_FramebufferHandleSlots, m_FreeFramebufferHandleIndices);

        // Clear physical resources that were bound via ImportTexture/ImportFramebuffer.
        // The slot entries are already invalidated above; clearing the physical vectors
        // releases Framebuffer refs so the destructor runs at the right time.
        for (auto& phys : m_PhysicalFramebuffers)
            phys.FB.Reset();
        m_PhysicalTextures.Reset();
        m_PhysicalFramebuffers.Reset();
        m_PhysicalBuffers.Reset();
        m_TextureExtracts.Empty();
        m_ExternalTextureSinkContracts.Reset();
        m_HistoryTextureExtracts.Empty();
        m_FramebufferExtracts.Empty();
        m_TemporalHistoryContracts.Reset();
        m_ExternalTextureSinks.clear();
        m_HistoryTextureSinks.clear();
        m_ExternallyBackedTransientTextures.clear();
        m_ExternallyBackedTransientFramebuffers.clear();
        m_Blackboard.Reset();
        m_TransientResourceDescs.clear();
        m_TransientPlan.Reset();
        m_ExplicitVersionProducers.clear();
        m_ResourceNames.Clear();
        m_PassNames.Clear();

        // Bump AFTER the blackboard/imported-resource wipe: any external cache
        // keyed off blackboard contents (RenderPipeline's populate fingerprint)
        // must observe a new generation so it repopulates next frame even when
        // every other hashed input is identical — the #530 reentry-cull bug.
        m_TopologyGeneration = NextTopologyGeneration();

        m_ResourceRegistryDirty = true;
    }

    void RenderGraph::AddNode(const Ref<RenderGraphNode>& node)
    {
        OLO_PROFILE_FUNCTION();
        OLO_CORE_ASSERT(node, "RenderGraph::AddNode requires a valid node");

        const std::string name(node->GetName());
        OLO_CORE_ASSERT(!name.empty(), "RenderGraph::AddNode requires a named node");
        OLO_CORE_ASSERT(!m_NodeLookup.contains(name),
                        "RenderGraph entries must have unique names");

        if (Levers::RenderGraphDiagnostics())
            OLO_CORE_TRACE("Adding graph node: {}", name);

        m_InsertionOrder.Add(name);

        m_NodeLookup[name] = node;
        SynchronizeGraphEntryLifecycle(node, m_PhysicalWidth, m_PhysicalHeight, GetEffectiveRenderScale());
        m_DependencyGraphDirty = true;
        m_ResourceRegistryDirty = true;
    }

    void RenderGraph::ImportResource(std::string_view name, const RGResourceDesc& desc)
    {
        auto importedDesc = desc;
        importedDesc.Imported = true;
        if (importedDesc.DebugName.IsEmpty())
            importedDesc.DebugName = name;

        m_ImportedResources[std::string(name)] = std::move(importedDesc);
        m_ResourceRegistryDirty = true;
    }

    void RenderGraph::ClearImportedResources()
    {
        m_ImportedResources.clear();
        m_TextureViewResourceDescs.clear();
        m_TextureViewDefinitions.clear();
        m_VersionAliasTargets.clear();
        m_LatestTextureHandlesByBaseName.clear();
        m_LatestBufferHandlesByBaseName.clear();
        m_LatestFramebufferHandlesByBaseName.clear();
        m_TextureBaseNameAliases.clear();
        m_FramebufferBaseNameAliases.clear();
        m_ExternalTextureSinkContracts.Reset();
        m_ExternalTextureSinks.clear();
        m_HistoryTextureSinks.clear();
        m_ExternallyBackedTransientTextures.clear();
        m_ExternallyBackedTransientFramebuffers.clear();
        m_ResourceRegistryDirty = true;

        // Every view handle a pass's Setup() captured is retired above, so a
        // cached build must not serve the next BuildFrameGraph whatever its key
        // says. The two declaration caches share one key and usually miss
        // together; they part when a populate invalidates the blackboard for
        // the NEXT frame (the SSR history resize does), and an invalidation made
        // then is re-armed by that frame's own build -- so the next frame
        // re-populated under a cached graph and every pass resolved stale
        // handles (AOApply's and SSR's asserts on every Deferred upscale toggle).
        // Enforced here, where the handles die, not at one caller.
        InvalidateBuildFrameGraphCache();
    }

    // =========================================================================
    // Typed import / resolve / extract
    // =========================================================================

    RGTextureHandle RenderGraph::AllocateTextureHandle(std::string_view name, u32 textureID, bool isHistory, bool isPlaceholder, std::string_view placeholderReason, RHI::ResourceHandle identity)
    {
        RGTextureHandle handle;

        // Prefer stable handle reuse by name so imported texture resources keep
        // a deterministic slot across frames (matching framebuffer behavior).
        // Without this, repeated ImportTexture(name, ...) churns slots and can
        // leave stale handle copies around during graph rebuild transitions.
        if (const auto existingIt = m_TextureHandlesByName.find(std::string(name));
            existingIt != m_TextureHandlesByName.end() &&
            existingIt->second.Index < static_cast<sizet>(m_TextureHandleSlots.Num()))
        {
            handle.Index = existingIt->second.Index;
            auto& slot = m_TextureHandleSlots[handle.Index];

            // If this slot was previously marked free, remove it from the free
            // list before reusing it to avoid duplicate allocations of the same index.
            // Tracked separately so we can decide whether to bump the generation
            // (free-list reuse always invalidates prior handles).
            const auto freeIt = std::ranges::find(m_FreeTextureHandleIndices,
                                                  handle.Index);
            const bool wasOnFreeList = (freeIt != m_FreeTextureHandleIndices.end());
            if (wasOnFreeList)
                m_FreeTextureHandleIndices.RemoveAt(freeIt - m_FreeTextureHandleIndices.begin(), 1, EAllowShrinking::No);

            if (handle.Index >= static_cast<sizet>(m_PhysicalTextures.Num()))
                m_PhysicalTextures.SetNum(static_cast<i64>(static_cast<sizet>(handle.Index) + 1u), EAllowShrinking::No);

            auto& phys = m_PhysicalTextures[handle.Index];

            // Compare prior backing state BEFORE we overwrite it. We only bump
            // the generation when something the handle actually identifies has
            // changed; otherwise re-importing the same resource keeps prior
            // handle copies valid (avoids invalidating every consumer each frame).
            const bool resourceChanged = (phys.TextureID != textureID) || !(phys.Handle == identity) ||
                                         (phys.IsHistory != isHistory);
            const bool placeholderChanged = (slot.IsPlaceholder != isPlaceholder) ||
                                            (slot.PlaceholderReason.ToView() != placeholderReason);
            const bool needsGenBump = wasOnFreeList || !slot.Alive || resourceChanged || placeholderChanged;

            if (slot.Generation == 0)
                slot.Generation = 1;
            if (needsGenBump)
                ++slot.Generation;

            slot.Alive = true;
            slot.Name = name;
            slot.IsPlaceholder = isPlaceholder;
            slot.PlaceholderReason = placeholderReason;
            slot.PlaceholderWarnedThisFrame = false;
            handle.Generation = slot.Generation;

            phys.TextureID = textureID;
            phys.Handle = identity;
            phys.IsHistory = isHistory;

            m_TextureHandlesByName[std::string(name)] = handle;
            return handle;
        }

        if (!m_FreeTextureHandleIndices.IsEmpty())
        {
            handle.Index = m_FreeTextureHandleIndices.Last();
            m_FreeTextureHandleIndices.Pop(EAllowShrinking::No);
            auto& slot = m_TextureHandleSlots[handle.Index];
            slot.Alive = true;
            slot.Name = name;
            slot.IsPlaceholder = isPlaceholder;
            slot.PlaceholderReason = placeholderReason;
            slot.PlaceholderWarnedThisFrame = false;
            // Free-list reuse hands this slot to a DIFFERENT resource, so the
            // generation must be bumped here, locally — not merely trusted to
            // have been bumped by whichever free path retired the slot. A
            // stale cached handle would otherwise resolve silently to the new
            // occupant's texture instead of failing its generation check.
            ++slot.Generation;
            if (slot.Generation == 0)
                slot.Generation = 1;
            handle.Generation = slot.Generation;

            if (handle.Index >= static_cast<sizet>(m_PhysicalTextures.Num()))
                m_PhysicalTextures.SetNum(static_cast<i64>(static_cast<sizet>(handle.Index) + 1u), EAllowShrinking::No);

            auto& phys = m_PhysicalTextures[handle.Index];
            phys.TextureID = textureID;
            phys.Handle = identity;
            phys.IsHistory = isHistory;
        }
        else
        {
            handle.Index = static_cast<u32>(static_cast<sizet>(m_TextureHandleSlots.Num()));
            handle.Generation = 1;

            HandleSlot slot;
            slot.Generation = 1;
            slot.Alive = true;
            slot.Name = name;
            slot.IsPlaceholder = isPlaceholder;
            slot.PlaceholderReason = placeholderReason;
            slot.PlaceholderWarnedThisFrame = false;
            m_TextureHandleSlots.Add(std::move(slot));

            PhysicalTexture phys;
            phys.TextureID = textureID;
            phys.Handle = identity;
            phys.IsHistory = isHistory;
            m_PhysicalTextures.Add(std::move(phys));
        }

        m_TextureHandlesByName[std::string(name)] = handle;
        return handle;
    }

    RGTextureHandle RenderGraph::CreateVersionedTextureHandle(const RGTextureHandle sourceHandle,
                                                              std::string_view versionedName,
                                                              std::string_view ownerPassName)
    {
        if (!sourceHandle.IsValid() || versionedName.empty())
            return {};

        const auto sourceResource = GetResourceName(sourceHandle);
        if (sourceResource.IsEmpty())
            return {};

        auto desc = BuildVersionedResourceDesc(sourceResource.ToView(),
                                               RGResourceHandle::Kind::Texture2D,
                                               versionedName);
        auto versionHandle = AllocateTransientTextureHandle(versionedName, desc);
        if (!ownerPassName.empty())
            m_ExplicitVersionProducers[std::string(versionedName)] = std::string(ownerPassName);
        if (versionHandle.IsValid())
        {
            // A version is a rename of the SAME physical resource (RMW
            // bookkeeping) — record the alias so Resolve*() returns the
            // source's physical and the transient planner never allocates a
            // separate backing for the version.
            m_VersionAliasTargets[std::string(versionedName)] = std::string(sourceResource);
            m_LatestTextureHandlesByBaseName[std::string(GetVersionLookupBaseName(sourceResource.ToView()))] = versionHandle;
        }

        return versionHandle;
    }

    RGFramebufferHandle RenderGraph::AllocateFramebufferHandle(std::string_view name, const Ref<Framebuffer>& fb, bool isPlaceholder, std::string_view placeholderReason)
    {
        RGFramebufferHandle handle;

        // PREFERRED PATH: stable handle reuse by name. If we already have a
        // slot bound to this name (regardless of Alive flag), reuse the same
        // slot index. This keeps imported framebuffer handles stable across
        // frames — without this, every Import* call creates a brand-new slot
        // (because ClearImportedResources only clears the descriptor map),
        // leaking thousands of slots and causing stale-handle ghost
        // rendering when consumers cache handles across frames.
        if (const auto existingIt = m_FramebufferHandlesByName.find(std::string(name));
            existingIt != m_FramebufferHandlesByName.end() &&
            existingIt->second.Index < static_cast<sizet>(m_FramebufferHandleSlots.Num()))
        {
            handle.Index = existingIt->second.Index;
            auto& slot = m_FramebufferHandleSlots[handle.Index];

            // If this slot was previously marked free, remove it from the free
            // list before reusing it. Free-list reuse always counts as a
            // backing-state change for generation purposes.
            const auto freeIt = std::ranges::find(m_FreeFramebufferHandleIndices,
                                                  handle.Index);
            const bool wasOnFreeList = (freeIt != m_FreeFramebufferHandleIndices.end());
            if (wasOnFreeList)
                m_FreeFramebufferHandleIndices.RemoveAt(freeIt - m_FreeFramebufferHandleIndices.begin(), 1, EAllowShrinking::No);

            if (handle.Index >= static_cast<sizet>(m_PhysicalFramebuffers.Num()))
                m_PhysicalFramebuffers.SetNum(static_cast<i64>(static_cast<sizet>(handle.Index) + 1u), EAllowShrinking::No);

            auto& phys = m_PhysicalFramebuffers[handle.Index];

            // Bump generation only when the backing resource or placeholder
            // state actually changes. A no-op re-import keeps prior handle
            // copies valid, so consumers caching handles across frames don't
            // get spuriously invalidated.
            const bool resourceChanged = (phys.FB.get() != fb.get());
            const bool placeholderChanged = (slot.IsPlaceholder != isPlaceholder) ||
                                            (slot.PlaceholderReason.ToView() != placeholderReason);
            const bool needsGenBump = wasOnFreeList || !slot.Alive || resourceChanged || placeholderChanged;

            if (slot.Generation == 0)
                slot.Generation = 1;
            if (needsGenBump)
                ++slot.Generation;

            slot.Alive = true;
            slot.Name = name;
            slot.IsPlaceholder = isPlaceholder;
            slot.PlaceholderReason = placeholderReason;
            slot.PlaceholderWarnedThisFrame = false;
            handle.Generation = slot.Generation;

            phys.FB = fb;
            m_FramebufferHandlesByName[std::string(name)] = handle;
            return handle;
        }

        if (!m_FreeFramebufferHandleIndices.IsEmpty())
        {
            handle.Index = m_FreeFramebufferHandleIndices.Last();
            m_FreeFramebufferHandleIndices.Pop(EAllowShrinking::No);
            auto& slot = m_FramebufferHandleSlots[handle.Index];
            slot.Alive = true;
            slot.Name = name;
            slot.IsPlaceholder = isPlaceholder;
            slot.PlaceholderReason = placeholderReason;
            slot.PlaceholderWarnedThisFrame = false;
            // Free-list reuse hands this slot to a DIFFERENT resource — bump
            // the generation locally so stale cached handles fail their
            // generation check instead of silently resolving to the new
            // occupant's framebuffer (see the texture allocator's twin).
            ++slot.Generation;
            if (slot.Generation == 0)
                slot.Generation = 1;
            handle.Generation = slot.Generation;

            if (handle.Index >= static_cast<sizet>(m_PhysicalFramebuffers.Num()))
                m_PhysicalFramebuffers.SetNum(static_cast<i64>(static_cast<sizet>(handle.Index) + 1u), EAllowShrinking::No);

            m_PhysicalFramebuffers[handle.Index].FB = fb;
        }
        else
        {
            // CRITICAL: keep slots & physicals in lockstep. If a prior
            // operation cleared one but not the other, push_back here
            // would leave handle.Index OOB on the smaller vector.
            const sizet slotsBefore = static_cast<sizet>(m_FramebufferHandleSlots.Num());
            const sizet physBefore = static_cast<sizet>(m_PhysicalFramebuffers.Num());
            if (slotsBefore != physBefore)
            {
                OLO_CORE_ERROR("RG-FB-WRITE [SIZE MISMATCH BEFORE PUSH]: slots.size={} physicals.size={} freeFB.size={} — vectors out of sync!",
                               slotsBefore, physBefore, static_cast<sizet>(m_FreeFramebufferHandleIndices.Num()));
                // Re-sync to keep things from crashing.
                const sizet target = std::max(slotsBefore, physBefore);
                m_FramebufferHandleSlots.SetNum(static_cast<i64>(target), EAllowShrinking::No);
                m_PhysicalFramebuffers.SetNum(static_cast<i64>(target), EAllowShrinking::No);
            }

            handle.Index = static_cast<u32>(static_cast<sizet>(m_FramebufferHandleSlots.Num()));
            handle.Generation = 1;

            HandleSlot slot;
            slot.Generation = 1;
            slot.Alive = true;
            slot.Name = name;
            slot.IsPlaceholder = isPlaceholder;
            slot.PlaceholderReason = placeholderReason;
            slot.PlaceholderWarnedThisFrame = false;
            m_FramebufferHandleSlots.Add(std::move(slot));

            PhysicalFramebuffer phys;
            phys.FB = fb;
            m_PhysicalFramebuffers.Add(std::move(phys));
        }

        m_FramebufferHandlesByName[std::string(name)] = handle;
        return handle;
    }

    RGFramebufferHandle RenderGraph::CreateVersionedFramebufferHandle(const RGFramebufferHandle sourceHandle,
                                                                      std::string_view versionedName,
                                                                      std::string_view ownerPassName)
    {
        if (!sourceHandle.IsValid() || versionedName.empty())
            return {};

        const auto sourceResource = GetResourceName(sourceHandle);
        if (sourceResource.IsEmpty())
            return {};

        auto desc = BuildVersionedResourceDesc(sourceResource.ToView(),
                                               RGResourceHandle::Kind::Framebuffer,
                                               versionedName);
        auto versionHandle = AllocateTransientFramebufferHandle(versionedName, desc);
        if (!ownerPassName.empty())
            m_ExplicitVersionProducers[std::string(versionedName)] = std::string(ownerPassName);
        if (versionHandle.IsValid())
        {
            // Same-physical rename — see CreateVersionedTextureHandle.
            m_VersionAliasTargets[std::string(versionedName)] = std::string(sourceResource);
            m_LatestFramebufferHandlesByBaseName[std::string(GetVersionLookupBaseName(sourceResource.ToView()))] = versionHandle;

            // Auto-publish versioned attachment views: every colour/depth
            // attachment view that was registered against the *base*
            // framebuffer needs a corresponding versioned sibling, otherwise
            // `GetTextureHandle(baseViewName)` (which is what the post-process
            // chain's `ReadFirstValidVersionedInputForPass` ultimately calls)
            // falls back to the base view. The base view's dependency points
            // at the base framebuffer's writer (e.g. ScenePass /
            // DeferredLightingPass), so the pass that produced *this* new
            // version is orphaned and reachability culls it with "No
            // downstream reader". Republishing the views forces the
            // latest-version map for each view name to point at this
            // version's sibling, which traces back to this pass instead.
            //
            // Without this, every RMW pass that writes a new SceneColor
            // version has to remember to publish its own versioned
            // SceneColorTexture (and any other attachment views) — a
            // boilerplate trap that bit us through ForwardOverlayPass +
            // 5 siblings before this fix landed.
            const auto versionTag = versionedName.find('@') != std::string_view::npos
                                        ? versionedName.substr(versionedName.find('@') + 1u)
                                        : std::string_view{};
            if (!versionTag.empty())
            {
                // Snapshot the view names first so we don't mutate the map
                // while iterating it.
                struct PendingVersionedView
                {
                    std::string BaseViewName;
                    u32 AttachmentIndex = 0u;
                    TextureViewKind Kind = TextureViewKind::FramebufferColorAttachment;
                };
                std::vector<PendingVersionedView> pending;
                pending.reserve(8u);
                const auto physicalParent = [this](FString resource)
                {
                    for (u32 depth = 0; depth < kMaxVersionAliasDepth; ++depth)
                    {
                        const auto alias = m_VersionAliasTargets.find(resource.ToView());
                        if (alias == m_VersionAliasTargets.end())
                            break;
                        resource = alias->second;
                    }
                    return resource;
                };
                const auto sourceParent = physicalParent(sourceResource);
                for (const auto& [viewName, def] : m_TextureViewDefinitions)
                {
                    // A rename of a rename still publishes the canonical
                    // attachment views of the original physical framebuffer.
                    if (physicalParent(def.ParentResource) != sourceParent)
                        continue;
                    if (def.Kind != TextureViewKind::FramebufferColorAttachment &&
                        def.Kind != TextureViewKind::FramebufferDepthAttachment)
                        continue;
                    // Skip views that are already a versioned variant —
                    // only the canonical base views should seed siblings.
                    if (viewName.find('@') != std::string::npos)
                        continue;
                    pending.push_back({ viewName, def.AttachmentIndex, def.Kind });
                }
                for (const auto& entry : pending)
                {
                    const auto versionedViewName = entry.BaseViewName + "@" + std::string(versionTag);
                    if (entry.Kind == TextureViewKind::FramebufferColorAttachment)
                    {
                        [[maybe_unused]] const auto created =
                            CreateFramebufferAttachmentView(versionedViewName, versionHandle, entry.AttachmentIndex);
                    }
                    else // FramebufferDepthAttachment
                    {
                        [[maybe_unused]] const auto created =
                            CreateFramebufferDepthAttachmentView(versionedViewName, versionHandle);
                    }
                }
            }
        }

        return versionHandle;
    }

    RGBufferHandle RenderGraph::AllocateBufferHandle(std::string_view name, u32 bufferID, bool isPlaceholder, std::string_view placeholderReason, RHI::ResourceHandle identity)
    {
        RGBufferHandle handle;

        // Stable handle reuse by name, mirroring textures/framebuffers.
        if (const auto existingIt = m_BufferHandlesByName.find(std::string(name));
            existingIt != m_BufferHandlesByName.end() &&
            existingIt->second.Index < static_cast<sizet>(m_BufferHandleSlots.Num()))
        {
            handle.Index = existingIt->second.Index;
            auto& slot = m_BufferHandleSlots[handle.Index];

            // If this slot was previously marked free, remove it from the free
            // list before reusing it. Free-list reuse always counts as a
            // backing-state change for generation purposes.
            const auto freeIt = std::ranges::find(m_FreeBufferHandleIndices,
                                                  handle.Index);
            const bool wasOnFreeList = (freeIt != m_FreeBufferHandleIndices.end());
            if (wasOnFreeList)
                m_FreeBufferHandleIndices.RemoveAt(freeIt - m_FreeBufferHandleIndices.begin(), 1, EAllowShrinking::No);

            if (handle.Index >= static_cast<sizet>(m_PhysicalBuffers.Num()))
                m_PhysicalBuffers.SetNum(static_cast<i64>(static_cast<sizet>(handle.Index) + 1u), EAllowShrinking::No);

            auto& phys = m_PhysicalBuffers[handle.Index];

            // Bump generation only when the backing resource or placeholder
            // state actually changes. A no-op re-import keeps prior handle
            // copies valid for callers caching handles across frames.
            // Native and identity imports are alternative currencies. Switching
            // either retires cached handles before publishing the new backing.
            const bool resourceChanged = (phys.BufferID != bufferID) || (phys.Handle != identity);
            const bool placeholderChanged = (slot.IsPlaceholder != isPlaceholder) ||
                                            (slot.PlaceholderReason.ToView() != placeholderReason);
            const bool needsGenBump = wasOnFreeList || !slot.Alive || resourceChanged || placeholderChanged;

            if (slot.Generation == 0)
                slot.Generation = 1;
            if (needsGenBump)
                ++slot.Generation;

            slot.Alive = true;
            slot.Name = name;
            slot.IsPlaceholder = isPlaceholder;
            slot.PlaceholderReason = placeholderReason;
            slot.PlaceholderWarnedThisFrame = false;
            handle.Generation = slot.Generation;

            phys.BufferID = bufferID;
            // The native import supplies a null identity; the typed import
            // supplies a zero native ID. Replace both backing fields together.
            phys.Handle = identity;
            m_BufferHandlesByName[std::string(name)] = handle;
            return handle;
        }

        if (!m_FreeBufferHandleIndices.IsEmpty())
        {
            handle.Index = m_FreeBufferHandleIndices.Last();
            m_FreeBufferHandleIndices.Pop(EAllowShrinking::No);
            auto& slot = m_BufferHandleSlots[handle.Index];
            slot.Alive = true;
            slot.Name = name;
            slot.IsPlaceholder = isPlaceholder;
            slot.PlaceholderReason = placeholderReason;
            slot.PlaceholderWarnedThisFrame = false;
            // Free-list reuse hands this slot to a DIFFERENT resource — bump
            // the generation locally so stale cached handles fail their
            // generation check instead of silently resolving to the new
            // occupant (see the texture allocator's twin).
            ++slot.Generation;
            if (slot.Generation == 0)
                slot.Generation = 1;
            handle.Generation = slot.Generation;

            if (handle.Index >= static_cast<sizet>(m_PhysicalBuffers.Num()))
                m_PhysicalBuffers.SetNum(static_cast<i64>(static_cast<sizet>(handle.Index) + 1u), EAllowShrinking::No);

            m_PhysicalBuffers[handle.Index].BufferID = bufferID;
            m_PhysicalBuffers[handle.Index].Handle = identity;
        }
        else
        {
            handle.Index = static_cast<u32>(static_cast<sizet>(m_BufferHandleSlots.Num()));
            handle.Generation = 1;

            HandleSlot slot;
            slot.Generation = 1;
            slot.Alive = true;
            slot.Name = name;
            slot.IsPlaceholder = isPlaceholder;
            slot.PlaceholderReason = placeholderReason;
            slot.PlaceholderWarnedThisFrame = false;
            m_BufferHandleSlots.Add(std::move(slot));

            PhysicalBuffer phys;
            phys.BufferID = bufferID;
            phys.Handle = identity;
            m_PhysicalBuffers.Add(std::move(phys));
        }

        m_BufferHandlesByName[std::string(name)] = handle;
        return handle;
    }

    RGBufferHandle RenderGraph::CreateVersionedBufferHandle(const RGBufferHandle sourceHandle,
                                                            std::string_view versionedName,
                                                            std::string_view ownerPassName)
    {
        if (!sourceHandle.IsValid() || versionedName.empty())
            return {};

        const auto sourceResource = GetResourceName(sourceHandle);
        if (sourceResource.IsEmpty())
            return {};

        auto desc = BuildVersionedResourceDesc(sourceResource.ToView(),
                                               RGResourceHandle::Kind::StorageBuffer,
                                               versionedName);
        auto versionHandle = AllocateTransientBufferHandle(versionedName, desc);
        if (!ownerPassName.empty())
            m_ExplicitVersionProducers[std::string(versionedName)] = std::string(ownerPassName);
        if (versionHandle.IsValid())
        {
            // Same-physical rename — see CreateVersionedTextureHandle.
            m_VersionAliasTargets[std::string(versionedName)] = std::string(sourceResource);
            m_LatestBufferHandlesByBaseName[std::string(GetVersionLookupBaseName(sourceResource.ToView()))] = versionHandle;
        }

        return versionHandle;
    }

    // The one place the texture-import rules live. Both importers route through
    // it so they cannot drift on naming, placeholder handling or registry
    // invalidation — and, critically, so the identity reaches
    // AllocateTextureHandle as a PARAMETER. Stamping it onto the record after
    // the fact (the first shape of ImportTextureHandle) left it invisible to
    // that function's change detection, which then never bumped the generation
    // for a handle import.
    //
    // `textureID` and `identity` are ALTERNATIVES, never both — see
    // PhysicalTexture. Each importer supplies one and the null form of the other.
    RGTextureHandle RenderGraph::ImportTextureCommon(std::string_view name, u32 textureID,
                                                     RHI::ResourceHandle identity,
                                                     const RGResourceDesc& desc)
    {
        RGResourceDesc importDesc = desc;
        importDesc.Imported = true;
        if (importDesc.Kind == RGResourceHandle::Kind::Unknown)
            importDesc.Kind = RGResourceHandle::Kind::Texture2D;
        if (importDesc.DebugName.IsEmpty())
            importDesc.DebugName = name;

        m_ImportedResources[std::string(name)] = importDesc;
        m_ResourceRegistryDirty = true;

        return AllocateTextureHandle(name, textureID, false, importDesc.IsPlaceholder,
                                     importDesc.PlaceholderReason.ToView(), identity);
    }

    RGTextureHandle RenderGraph::ImportTexture(std::string_view name, u32 textureID,
                                               const RGResourceDesc& desc)
    {
        return ImportTextureCommon(name, textureID, RHI::ResourceHandle{}, desc);
    }

    RGTextureHandle RenderGraph::ImportTextureHandle(std::string_view name, RHI::ResourceHandle texture,
                                                     const RGResourceDesc& desc)
    {
        return ImportTextureCommon(name, 0u, texture, desc);
    }

    RGFramebufferHandle RenderGraph::ImportFramebuffer(std::string_view name,
                                                       const Ref<Framebuffer>& fb,
                                                       const RGResourceDesc& desc)
    {
        RGResourceDesc importDesc = desc;
        importDesc.Imported = true;
        if (importDesc.Kind == RGResourceHandle::Kind::Unknown)
            importDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        if (importDesc.DebugName.IsEmpty())
            importDesc.DebugName = name;

        m_ImportedResources[std::string(name)] = importDesc;
        m_ResourceRegistryDirty = true;

        return AllocateFramebufferHandle(name, fb, importDesc.IsPlaceholder, importDesc.PlaceholderReason.ToView());
    }

    RGBufferHandle RenderGraph::ImportBuffer(std::string_view name, u32 bufferID,
                                             const RGResourceDesc& desc)
    {
        RGResourceDesc importDesc = desc;
        importDesc.Imported = true;
        if (importDesc.Kind == RGResourceHandle::Kind::Unknown)
            importDesc.Kind = RGResourceHandle::Kind::UniformBuffer;
        if (importDesc.DebugName.IsEmpty())
            importDesc.DebugName = name;

        m_ImportedResources[std::string(name)] = importDesc;
        m_ResourceRegistryDirty = true;

        return AllocateBufferHandle(name, bufferID, importDesc.IsPlaceholder, importDesc.PlaceholderReason.ToView());
    }

    RGBufferHandle RenderGraph::ImportBufferHandle(std::string_view name, RHI::ResourceHandle buffer,
                                                   const RGResourceDesc& desc)
    {
        RGResourceDesc importDesc = desc;
        importDesc.Imported = true;
        if (importDesc.Kind == RGResourceHandle::Kind::Unknown)
            importDesc.Kind = RGResourceHandle::Kind::UniformBuffer;
        if (importDesc.DebugName.IsEmpty())
            importDesc.DebugName = name;

        m_ImportedResources[std::string(name)] = importDesc;
        m_ResourceRegistryDirty = true;

        return AllocateBufferHandle(name, 0u, importDesc.IsPlaceholder, importDesc.PlaceholderReason.ToView(), buffer);
    }

    RGTextureHandle RenderGraph::ImportHistory(std::string_view name, u32 textureID,
                                               const RGResourceDesc& desc)
    {
        if (textureID == 0)
            return {};

        RGResourceDesc importDesc = desc;
        importDesc.Imported = true;
        if (importDesc.Kind == RGResourceHandle::Kind::Unknown)
            importDesc.Kind = RGResourceHandle::Kind::Texture2D;
        if (importDesc.DebugName.IsEmpty())
            importDesc.DebugName = name;

        m_ImportedResources[std::string(name)] = importDesc;
        m_ResourceRegistryDirty = true;

        return AllocateTextureHandle(name, textureID, /*isHistory=*/true, importDesc.IsPlaceholder, importDesc.PlaceholderReason.ToView());
    }

    RGTextureHandle RenderGraph::ImportHistoryHandle(std::string_view name, RHI::ResourceHandle texture,
                                                     const RGResourceDesc& desc)
    {
        if (!texture.IsValid())
            return {};

        RGResourceDesc importDesc = desc;
        importDesc.Imported = true;
        if (importDesc.Kind == RGResourceHandle::Kind::Unknown)
            importDesc.Kind = RGResourceHandle::Kind::Texture2D;
        if (importDesc.DebugName.IsEmpty())
            importDesc.DebugName = name;

        m_ImportedResources[std::string(name)] = importDesc;
        m_ResourceRegistryDirty = true;

        // The identity is threaded in as a PARAMETER, not stamped on after the
        // fact: AllocateTextureHandle's change detection decides whether to
        // retire prior handles, and a value assigned afterwards is invisible to
        // it (see the ImportTextureHandle story in
        // docs/agent-rules/rhi-abstraction-boundary.md).
        return AllocateTextureHandle(name, 0u, /*isHistory=*/true, importDesc.IsPlaceholder,
                                     importDesc.PlaceholderReason.ToView(), texture);
    }

    RGTextureHandle RenderGraph::CreateFramebufferAttachmentView(std::string_view name,
                                                                 const RGFramebufferHandle framebufferHandle,
                                                                 const u32 colorAttachmentIndex)
    {
        if (name.empty() || !framebufferHandle.IsValid())
            return {};

        const auto parentResource = std::string(GetResourceName(framebufferHandle));
        if (parentResource.empty())
            return {};

        const auto* parentInfo = FindRegisteredResource(parentResource);
        if (!parentInfo || parentInfo->Desc.Kind != RGResourceHandle::Kind::Framebuffer)
        {
            OLO_CORE_ERROR("RenderGraph::CreateFramebufferAttachmentView: parent '{}' is not a registered framebuffer resource",
                           parentResource);
            return {};
        }

        const auto isDepthFormat = [](const RGResourceFormat format)
        {
            return format == RGResourceFormat::Depth24Stencil8 ||
                   format == RGResourceFormat::Depth32Float ||
                   format == RGResourceFormat::Unknown;
        };

        RGResourceDesc viewDesc = parentInfo->Desc;
        viewDesc.Kind = RGResourceHandle::Kind::Texture2D;
        viewDesc.DebugName = name;
        viewDesc.Attachments.Reset();
        viewDesc.DepthOrLayers = 1u;

        if (!parentInfo->Desc.Attachments.IsEmpty())
        {
            if (colorAttachmentIndex >= parentInfo->Desc.Attachments.Num())
            {
                OLO_CORE_ERROR("RenderGraph::CreateFramebufferAttachmentView: attachment index {} is out of range for framebuffer '{}'",
                               colorAttachmentIndex,
                               parentResource);
                return {};
            }

            const auto attachmentFormat = parentInfo->Desc.Attachments[colorAttachmentIndex];
            if (isDepthFormat(attachmentFormat))
            {
                OLO_CORE_ERROR("RenderGraph::CreateFramebufferAttachmentView: attachment index {} of '{}' is not a colour attachment",
                               colorAttachmentIndex,
                               parentResource);
                return {};
            }

            viewDesc.Format = attachmentFormat;
        }
        else
        {
            if (colorAttachmentIndex != 0u || isDepthFormat(parentInfo->Desc.Format))
            {
                OLO_CORE_ERROR("RenderGraph::CreateFramebufferAttachmentView: framebuffer '{}' has no matching colour attachment {}",
                               parentResource,
                               colorAttachmentIndex);
                return {};
            }

            viewDesc.Format = parentInfo->Desc.Format;
        }

        const auto stableName = std::string(name);
        m_TextureViewDefinitions[stableName] = TextureViewDefinition{
            .ParentResource = parentResource,
            .Kind = TextureViewKind::FramebufferColorAttachment,
            .AttachmentIndex = colorAttachmentIndex,
        };
        m_TextureViewResourceDescs[stableName] = viewDesc;
        m_ResourceRegistryDirty = true;

        const auto handle = AllocateTextureHandle(name, 0u, /*isHistory=*/false, viewDesc.IsPlaceholder, viewDesc.PlaceholderReason.ToView());
        if (handle.IsValid() && HasExplicitVersionQualifier(stableName))
            m_LatestTextureHandlesByBaseName[std::string(GetVersionLookupBaseName(stableName))] = handle;
        return handle;
    }

    RGTextureHandle RenderGraph::CreateFramebufferDepthAttachmentView(std::string_view name,
                                                                      const RGFramebufferHandle framebufferHandle)
    {
        if (name.empty() || !framebufferHandle.IsValid())
            return {};

        const auto parentResource = std::string(GetResourceName(framebufferHandle));
        if (parentResource.empty())
            return {};

        const auto* parentInfo = FindRegisteredResource(parentResource);
        if (!parentInfo || parentInfo->Desc.Kind != RGResourceHandle::Kind::Framebuffer)
        {
            OLO_CORE_ERROR("RenderGraph::CreateFramebufferDepthAttachmentView: parent '{}' is not a registered framebuffer resource",
                           parentResource);
            return {};
        }

        const auto isDepthFormat = [](const RGResourceFormat format)
        {
            return format == RGResourceFormat::Depth24Stencil8 ||
                   format == RGResourceFormat::Depth32Float;
        };

        RGResourceDesc viewDesc = parentInfo->Desc;
        viewDesc.Kind = RGResourceHandle::Kind::Texture2D;
        viewDesc.DebugName = name;
        viewDesc.Attachments.Reset();
        viewDesc.DepthOrLayers = 1u;

        if (!parentInfo->Desc.Attachments.IsEmpty())
        {
            if (const auto depthIt = std::ranges::find_if(parentInfo->Desc.Attachments,
                                                          [&isDepthFormat](const RGResourceFormat format)
                                                          {
                                                              return isDepthFormat(format);
                                                          });
                depthIt != parentInfo->Desc.Attachments.end())
            {
                viewDesc.Format = *depthIt;
            }
            else
            {
                OLO_CORE_ERROR("RenderGraph::CreateFramebufferDepthAttachmentView: framebuffer '{}' has no depth attachment",
                               parentResource);
                return {};
            }
        }
        else
        {
            if (!isDepthFormat(parentInfo->Desc.Format))
            {
                OLO_CORE_ERROR("RenderGraph::CreateFramebufferDepthAttachmentView: framebuffer '{}' has no depth attachment",
                               parentResource);
                return {};
            }

            viewDesc.Format = parentInfo->Desc.Format;
        }

        const auto stableName = std::string(name);
        m_TextureViewDefinitions[stableName] = TextureViewDefinition{
            .ParentResource = parentResource,
            .Kind = TextureViewKind::FramebufferDepthAttachment,
            .AttachmentIndex = 0u,
        };
        m_TextureViewResourceDescs[stableName] = viewDesc;
        m_ResourceRegistryDirty = true;

        const auto handle = AllocateTextureHandle(name, 0u, /*isHistory=*/false, viewDesc.IsPlaceholder, viewDesc.PlaceholderReason.ToView());
        if (handle.IsValid() && HasExplicitVersionQualifier(stableName))
            m_LatestTextureHandlesByBaseName[std::string(GetVersionLookupBaseName(stableName))] = handle;
        return handle;
    }

    RGTextureHandle RenderGraph::CreateTextureMipView(std::string_view name,
                                                      const RGTextureHandle textureHandle,
                                                      const u32 mipLevel)
    {
        if (name.empty() || !textureHandle.IsValid())
            return {};

        const auto parentResource = std::string(GetResourceName(textureHandle));
        if (parentResource.empty())
            return {};

        if (m_TextureViewDefinitions.find(parentResource) != m_TextureViewDefinitions.end())
        {
            OLO_CORE_ERROR("RenderGraph::CreateTextureMipView: nested texture views are not supported for '{}'",
                           parentResource);
            return {};
        }

        const auto* parentInfo = FindRegisteredResource(parentResource);
        if (!parentInfo)
        {
            OLO_CORE_ERROR("RenderGraph::CreateTextureMipView: parent '{}' is not a registered texture resource",
                           parentResource);
            return {};
        }

        const auto isTextureKind = [](const RGResourceHandle::Kind kind)
        {
            return kind == RGResourceHandle::Kind::Texture2D ||
                   kind == RGResourceHandle::Kind::Texture2DArray ||
                   kind == RGResourceHandle::Kind::Texture3D ||
                   kind == RGResourceHandle::Kind::TextureCube ||
                   kind == RGResourceHandle::Kind::TextureCubeArray;
        };

        if (!isTextureKind(parentInfo->Desc.Kind))
        {
            OLO_CORE_ERROR("RenderGraph::CreateTextureMipView: parent '{}' is not a registered texture resource",
                           parentResource);
            return {};
        }

        if (const auto parentMipCount = std::max(parentInfo->Desc.MipLevels, 1u); mipLevel >= parentMipCount)
        {
            OLO_CORE_ERROR("RenderGraph::CreateTextureMipView: mip level {} is out of range for '{}' (mipCount={})",
                           mipLevel,
                           parentResource,
                           parentMipCount);
            return {};
        }

        const auto mipDimension = [](u32 dimension, const u32 targetMip)
        {
            if (dimension == 0u)
                return 0u;

            for (u32 mip = 0u; mip < targetMip; ++mip)
                dimension = std::max(dimension / 2u, 1u);

            return dimension;
        };

        RGResourceDesc viewDesc = parentInfo->Desc;
        viewDesc.DebugName = name;
        viewDesc.Attachments.Reset();
        viewDesc.Width = mipDimension(parentInfo->Desc.Width, mipLevel);
        viewDesc.Height = mipDimension(parentInfo->Desc.Height, mipLevel);
        viewDesc.MipLevels = 1u;

        const auto stableName = std::string(name);
        m_TextureViewDefinitions[stableName] = TextureViewDefinition{
            .ParentResource = parentResource,
            .Kind = TextureViewKind::TextureMip,
            .AttachmentIndex = 0u,
            .ParentRange = RGSubresourceRange::Mip(mipLevel),
        };
        m_TextureViewResourceDescs[stableName] = viewDesc;
        m_ResourceRegistryDirty = true;

        return AllocateTextureHandle(name, 0u, /*isHistory=*/false, viewDesc.IsPlaceholder, viewDesc.PlaceholderReason.ToView());
    }

    RGTextureHandle RenderGraph::CreateTextureArrayLayerView(std::string_view name,
                                                             const RGTextureHandle textureHandle,
                                                             const u32 layerIndex)
    {
        if (name.empty() || !textureHandle.IsValid())
            return {};

        const auto parentResource = std::string(GetResourceName(textureHandle));
        if (parentResource.empty())
            return {};

        if (m_TextureViewDefinitions.find(parentResource) != m_TextureViewDefinitions.end())
        {
            OLO_CORE_ERROR("RenderGraph::CreateTextureArrayLayerView: nested texture views are not supported for '{}'",
                           parentResource);
            return {};
        }

        const auto* parentInfo = FindRegisteredResource(parentResource);
        if (!parentInfo || parentInfo->Desc.Kind != RGResourceHandle::Kind::Texture2DArray)
        {
            OLO_CORE_ERROR("RenderGraph::CreateTextureArrayLayerView: parent '{}' is not a registered texture-array resource",
                           parentResource);
            return {};
        }

        if (const auto parentLayerCount = std::max(parentInfo->Desc.DepthOrLayers, 1u); layerIndex >= parentLayerCount)
        {
            OLO_CORE_ERROR("RenderGraph::CreateTextureArrayLayerView: layer index {} is out of range for '{}' (layerCount={})",
                           layerIndex,
                           parentResource,
                           parentLayerCount);
            return {};
        }

        RGResourceDesc viewDesc = parentInfo->Desc;
        viewDesc.DebugName = name;
        viewDesc.Attachments.Reset();
        viewDesc.DepthOrLayers = 1u;

        const auto stableName = std::string(name);
        m_TextureViewDefinitions[stableName] = TextureViewDefinition{
            .ParentResource = parentResource,
            .Kind = TextureViewKind::TextureArrayLayer,
            .AttachmentIndex = 0u,
            .ParentRange = RGSubresourceRange::Layer(layerIndex),
        };
        m_TextureViewResourceDescs[stableName] = viewDesc;
        m_ResourceRegistryDirty = true;

        return AllocateTextureHandle(name, 0u, /*isHistory=*/false, viewDesc.IsPlaceholder, viewDesc.PlaceholderReason.ToView());
    }

    u32 RenderGraph::GetTextureViewLayerIndex(std::string_view name) const
    {
        const auto viewIt = m_TextureViewDefinitions.find(std::string(name));
        if (viewIt == m_TextureViewDefinitions.end())
            return 0u;

        // An array-layer view records the layer in BaseLayer; a cube-face view
        // records the face in BaseSlice (see CreateTextureCubeFaceView). Both
        // are the z offset glGetTextureSubImage wants. Every other view kind
        // (mip / multisample-resolve / framebuffer attachment) addresses layer 0
        // of its parent.
        switch (viewIt->second.Kind)
        {
            case TextureViewKind::TextureArrayLayer:
                return viewIt->second.ParentRange.BaseLayer;
            case TextureViewKind::TextureCubeFace:
                return viewIt->second.ParentRange.BaseSlice;
            default:
                return 0u;
        }
    }

    RGTextureHandle RenderGraph::CreateTextureCubeFaceView(std::string_view name,
                                                           const RGTextureHandle textureHandle,
                                                           const u32 faceIndex)
    {
        if (name.empty() || !textureHandle.IsValid())
            return {};

        const auto parentResource = std::string(GetResourceName(textureHandle));
        if (parentResource.empty())
            return {};

        if (m_TextureViewDefinitions.find(parentResource) != m_TextureViewDefinitions.end())
        {
            OLO_CORE_ERROR("RenderGraph::CreateTextureCubeFaceView: nested texture views are not supported for '{}'",
                           parentResource);
            return {};
        }

        const auto* parentInfo = FindRegisteredResource(parentResource);
        if (!parentInfo || parentInfo->Desc.Kind != RGResourceHandle::Kind::TextureCube)
        {
            OLO_CORE_ERROR("RenderGraph::CreateTextureCubeFaceView: parent '{}' is not a registered cubemap resource",
                           parentResource);
            return {};
        }

        if (faceIndex >= 6u)
        {
            OLO_CORE_ERROR("RenderGraph::CreateTextureCubeFaceView: face index {} is out of range for '{}'",
                           faceIndex,
                           parentResource);
            return {};
        }

        RGResourceDesc viewDesc = parentInfo->Desc;
        viewDesc.DebugName = name;
        viewDesc.Attachments.Reset();
        viewDesc.DepthOrLayers = 1u;

        RGSubresourceRange faceRange{};
        faceRange.BaseSlice = faceIndex;
        faceRange.SliceCount = 1u;

        const auto stableName = std::string(name);
        m_TextureViewDefinitions[stableName] = TextureViewDefinition{
            .ParentResource = parentResource,
            .Kind = TextureViewKind::TextureCubeFace,
            .AttachmentIndex = 0u,
            .ParentRange = faceRange,
        };
        m_TextureViewResourceDescs[stableName] = viewDesc;
        m_ResourceRegistryDirty = true;

        return AllocateTextureHandle(name, 0u, /*isHistory=*/false, viewDesc.IsPlaceholder, viewDesc.PlaceholderReason.ToView());
    }

    RGTextureHandle RenderGraph::CreateTextureMultisampleResolveView(std::string_view name,
                                                                     const RGTextureHandle multisampleTextureHandle,
                                                                     const RGTextureHandle resolvedTextureHandle)
    {
        if (name.empty() || !multisampleTextureHandle.IsValid() || !resolvedTextureHandle.IsValid())
            return {};

        const auto parentResource = std::string(GetResourceName(multisampleTextureHandle));
        const auto backingResource = std::string(GetResourceName(resolvedTextureHandle));
        if (parentResource.empty() || backingResource.empty())
            return {};

        const auto* parentInfo = FindRegisteredResource(parentResource);
        const auto* backingInfo = FindRegisteredResource(backingResource);
        if (!parentInfo || !backingInfo)
        {
            OLO_CORE_ERROR("RenderGraph::CreateTextureMultisampleResolveView: parent '{}' or backing '{}' is not a registered texture resource",
                           parentResource,
                           backingResource);
            return {};
        }

        const auto isTextureKind = [](const RGResourceHandle::Kind kind)
        {
            return kind == RGResourceHandle::Kind::Texture2D ||
                   kind == RGResourceHandle::Kind::Texture2DArray ||
                   kind == RGResourceHandle::Kind::Texture3D ||
                   kind == RGResourceHandle::Kind::TextureCube ||
                   kind == RGResourceHandle::Kind::TextureCubeArray;
        };

        if (!isTextureKind(parentInfo->Desc.Kind) || !isTextureKind(backingInfo->Desc.Kind))
        {
            OLO_CORE_ERROR("RenderGraph::CreateTextureMultisampleResolveView: parent '{}' or backing '{}' is not a registered texture resource",
                           parentResource,
                           backingResource);
            return {};
        }

        if (parentInfo->Desc.Samples <= 1u)
        {
            OLO_CORE_ERROR("RenderGraph::CreateTextureMultisampleResolveView: parent '{}' is not multisampled (samples={})",
                           parentResource,
                           parentInfo->Desc.Samples);
            return {};
        }

        if (std::max(backingInfo->Desc.Samples, 1u) != 1u)
        {
            OLO_CORE_ERROR("RenderGraph::CreateTextureMultisampleResolveView: backing '{}' must be single-sample (samples={})",
                           backingResource,
                           backingInfo->Desc.Samples);
            return {};
        }

        if (parentInfo->Desc.Kind != backingInfo->Desc.Kind ||
            parentInfo->Desc.Format != backingInfo->Desc.Format ||
            parentInfo->Desc.Width != backingInfo->Desc.Width ||
            parentInfo->Desc.Height != backingInfo->Desc.Height ||
            std::max(parentInfo->Desc.DepthOrLayers, 1u) != std::max(backingInfo->Desc.DepthOrLayers, 1u))
        {
            OLO_CORE_ERROR("RenderGraph::CreateTextureMultisampleResolveView: parent '{}' and backing '{}' descriptors do not match",
                           parentResource,
                           backingResource);
            return {};
        }

        auto viewDesc = backingInfo->Desc;
        viewDesc.DebugName = name;
        viewDesc.Attachments.Reset();
        viewDesc.Samples = 1u;

        const auto stableName = std::string(name);
        m_TextureViewDefinitions[stableName] = TextureViewDefinition{
            .ParentResource = parentResource,
            .BackingResource = backingResource,
            .Kind = TextureViewKind::TextureMultisampleResolve,
            .AttachmentIndex = 0u,
            .ParentRange = RGSubresourceRange::Full(),
        };
        m_TextureViewResourceDescs[stableName] = viewDesc;
        m_ResourceRegistryDirty = true;

        return AllocateTextureHandle(name, 0u, /*isHistory=*/false, viewDesc.IsPlaceholder, viewDesc.PlaceholderReason.ToView());
    }

    RHI::ResourceHandle RenderGraph::ResolveTextureHandle(RGTextureHandle handle) const
    {
        EnsureResourceRegistryBuilt();

        if (!handle.IsValid() || handle.Index >= static_cast<sizet>(m_PhysicalTextures.Num()))
            return {};
        if (handle.Index >= static_cast<sizet>(m_TextureHandleSlots.Num()))
            return {};
        const auto& slot = m_TextureHandleSlots[handle.Index];
        if (!slot.Alive || slot.Generation != handle.Generation)
            return {};

        // Views. This mirrors ResolveTexture's branch case for case, and it has
        // to: with the u32 facade forms gone (item 4) a view that answered the
        // null handle here would bind NOTHING, where before it fell back to a
        // native id. `ShadowMapCSMCascade*` is a TextureArrayLayer view, so the
        // earlier "leave subresource views to the native resolver" shortcut
        // would have silently unbound every cascade.
        if (const auto viewIt = m_TextureViewDefinitions.find(slot.Name.ToView());
            viewIt != m_TextureViewDefinitions.end())
        {
            const auto isTextureSubresourceView = [](const TextureViewKind kind)
            {
                return kind == TextureViewKind::TextureMip ||
                       kind == TextureViewKind::TextureArrayLayer ||
                       kind == TextureViewKind::TextureCubeFace;
            };

            if (viewIt->second.Kind == TextureViewKind::TextureMultisampleResolve)
            {
                if (const auto backingIt = m_TextureHandlesByName.find(viewIt->second.BackingResource);
                    backingIt != m_TextureHandlesByName.end() && IsTextureHandleCurrent(backingIt->second))
                {
                    return ResolveTextureHandle(backingIt->second);
                }
                return {};
            }

            // Deliberately the PARENT object, exactly as ResolveTexture does:
            // a sampler binding wants the whole texture and selects the layer /
            // face / mip in the shader. A CPU readback does not — see
            // GetTextureViewLayerIndex's comment.
            if (isTextureSubresourceView(viewIt->second.Kind))
            {
                if (const auto parentIt = m_TextureHandlesByName.find(viewIt->second.ParentResource);
                    parentIt != m_TextureHandlesByName.end() && IsTextureHandleCurrent(parentIt->second))
                {
                    return ResolveTextureHandle(parentIt->second);
                }
                return {};
            }

            // Attachment views resolve to the framebuffer's own attachment
            // identities, which migrated in slice 3 — so this path is fully on
            // the new currency regardless of how the parent was imported.
            if (const auto parentIt = m_FramebufferHandlesByName.find(viewIt->second.ParentResource);
                parentIt != m_FramebufferHandlesByName.end() && IsFramebufferHandleCurrent(parentIt->second))
            {
                if (auto framebuffer = ResolveFramebuffer(parentIt->second))
                {
                    if (viewIt->second.Kind == TextureViewKind::FramebufferDepthAttachment)
                        return framebuffer->GetDepthAttachmentHandle();
                    return framebuffer->GetColorAttachmentHandle(viewIt->second.AttachmentIndex);
                }
            }
            return {};
        }

        // A WriteNewVersion rename is bookkeeping over the SAME physical
        // resource: the version's own slot carries no backing, so the identity
        // lives on the base resource. The native resolver walks this chain and
        // this one must too — without it a migrated resource in any
        // read-modify-write chain resolves to the null handle on every
        // versioned read, which is indistinguishable at the call site from the
        // documented "imported as a native id" meaning below.
        //
        // Mirrors ResolveTexture's walk exactly: by-name (NOT GetTextureHandle,
        // whose latest-version redirect would loop), ITERATIVE and depth-capped
        // so a self- or mutually-referencing alias map cannot recurse the stack
        // to death.
        if (const auto aliasIt = m_VersionAliasTargets.find(slot.Name.ToView());
            aliasIt != m_VersionAliasTargets.end())
        {
            const FString* current = &aliasIt->second;
            for (u32 depth = 0; depth < kMaxVersionAliasDepth; ++depth)
            {
                const auto sourceIt = m_TextureHandlesByName.find(current->ToView());
                if (sourceIt == m_TextureHandlesByName.end() || !IsTextureHandleCurrent(sourceIt->second))
                    return {};

                // Terminal link — resolve it so view/placeholder handling still
                // runs. It is not itself a rename, so this cannot re-enter here.
                const auto nextIt = m_VersionAliasTargets.find(current->ToView());
                if (nextIt == m_VersionAliasTargets.end())
                    return ResolveTextureHandle(sourceIt->second);

                current = &nextIt->second;
            }

            return {};
        }

        // An entry imported as a native id has no identity to give. Callers must
        // migrate a resource's whole chain together; returning a fabricated
        // handle here would name nothing while claiming to name something.
        return m_PhysicalTextures[handle.Index].Handle;
    }

    u32 RenderGraph::ResolveTexture(RGTextureHandle handle) const
    {
        EnsureResourceRegistryBuilt();

        if (!handle.IsValid() || handle.Index >= static_cast<sizet>(m_PhysicalTextures.Num()))
            return 0;
        if (handle.Index >= static_cast<sizet>(m_TextureHandleSlots.Num()))
            return 0;
        const auto& slot = m_TextureHandleSlots[handle.Index];
        if (!slot.Alive || slot.Generation != handle.Generation)
            return 0;

        if (slot.IsPlaceholder && !slot.PlaceholderWarnedThisFrame)
        {
            OLO_CORE_WARN("RenderGraph: resolving placeholder texture resource '{}' (reason: {})",
                          slot.Name.ToView(),
                          slot.PlaceholderReason.IsEmpty() ? std::string_view("unspecified") : slot.PlaceholderReason.ToView());
            slot.PlaceholderWarnedThisFrame = true;
        }

        if (const auto viewIt = m_TextureViewDefinitions.find(slot.Name.ToView());
            viewIt != m_TextureViewDefinitions.end())
        {
            const auto isTextureSubresourceView = [](const TextureViewKind kind)
            {
                return kind == TextureViewKind::TextureMip ||
                       kind == TextureViewKind::TextureArrayLayer ||
                       kind == TextureViewKind::TextureCubeFace;
            };

            if (viewIt->second.Kind == TextureViewKind::TextureMultisampleResolve)
            {
                if (const auto backingIt = m_TextureHandlesByName.find(viewIt->second.BackingResource);
                    backingIt != m_TextureHandlesByName.end() && IsTextureHandleCurrent(backingIt->second))
                {
                    return ResolveTexture(backingIt->second);
                }

                return 0;
            }

            if (isTextureSubresourceView(viewIt->second.Kind))
            {
                if (const auto parentIt = m_TextureHandlesByName.find(viewIt->second.ParentResource);
                    parentIt != m_TextureHandlesByName.end() && IsTextureHandleCurrent(parentIt->second))
                {
                    return ResolveTexture(parentIt->second);
                }

                return 0;
            }

            if (const auto parentIt = m_FramebufferHandlesByName.find(viewIt->second.ParentResource);
                parentIt != m_FramebufferHandlesByName.end() && IsFramebufferHandleCurrent(parentIt->second))
            {
                if (auto framebuffer = ResolveFramebuffer(parentIt->second))
                {
                    if (viewIt->second.Kind == TextureViewKind::FramebufferDepthAttachment)
                        return framebuffer->GetDepthAttachmentRendererID();

                    return framebuffer->GetColorAttachmentRendererID(viewIt->second.AttachmentIndex);
                }
            }

            return 0;
        }

        // A WriteNewVersion rename resolves to its SOURCE's physical — the
        // version is dependency bookkeeping over the same resource, never a
        // separate allocation. Walk via the direct by-name map (NOT
        // GetTextureHandle, whose latest-version redirect would loop) so a
        // chain of versions terminates at the base resource.
        //
        // The walk is ITERATIVE and depth-capped rather than recursive: a
        // malformed (self- or mutually-referencing) alias map would otherwise
        // recurse until the stack dies. Bound matches
        // RenderGraphTransientPlanner's canonicalResourceName guard — real
        // chains are one hop, so this only ever fires on a corrupt map.
        if (const auto aliasIt = m_VersionAliasTargets.find(slot.Name.ToView());
            aliasIt != m_VersionAliasTargets.end())
        {
            const FString* current = &aliasIt->second;
            for (u32 depth = 0; depth < kMaxVersionAliasDepth; ++depth)
            {
                const auto sourceIt = m_TextureHandlesByName.find(current->ToView());
                if (sourceIt == m_TextureHandlesByName.end() || !IsTextureHandleCurrent(sourceIt->second))
                    return 0;

                // Terminal link — resolve it so view/placeholder handling still
                // runs. It is not itself a rename, so this cannot re-enter here.
                const auto nextIt = m_VersionAliasTargets.find(current->ToView());
                if (nextIt == m_VersionAliasTargets.end())
                    return ResolveTexture(sourceIt->second);

                current = &nextIt->second;
            }

            return 0;
        }

        return m_PhysicalTextures[handle.Index].TextureID;
    }

    Ref<Framebuffer> RenderGraph::ResolveFramebuffer(RGFramebufferHandle handle) const
    {
        EnsureResourceRegistryBuilt();

        if (!handle.IsValid() || handle.Index >= static_cast<sizet>(m_PhysicalFramebuffers.Num()))
            return nullptr;
        if (handle.Index >= static_cast<sizet>(m_FramebufferHandleSlots.Num()))
            return nullptr;
        const auto& slot = m_FramebufferHandleSlots[handle.Index];
        if (!slot.Alive || slot.Generation != handle.Generation)
            return nullptr;

        if (slot.IsPlaceholder && !slot.PlaceholderWarnedThisFrame)
        {
            OLO_CORE_WARN("RenderGraph: resolving placeholder framebuffer resource '{}' (reason: {})",
                          slot.Name.ToView(),
                          slot.PlaceholderReason.IsEmpty() ? std::string_view("unspecified") : slot.PlaceholderReason.ToView());
            slot.PlaceholderWarnedThisFrame = true;
        }

        // WriteNewVersion rename — resolve the source's physical, via the same
        // depth-capped iterative walk (see ResolveTexture for the full rationale).
        if (const auto aliasIt = m_VersionAliasTargets.find(slot.Name.ToView());
            aliasIt != m_VersionAliasTargets.end())
        {
            const FString* current = &aliasIt->second;
            for (u32 depth = 0; depth < kMaxVersionAliasDepth; ++depth)
            {
                const auto sourceIt = m_FramebufferHandlesByName.find(current->ToView());
                if (sourceIt == m_FramebufferHandlesByName.end() || !IsFramebufferHandleCurrent(sourceIt->second))
                    return nullptr;

                const auto nextIt = m_VersionAliasTargets.find(current->ToView());
                if (nextIt == m_VersionAliasTargets.end())
                    return ResolveFramebuffer(sourceIt->second);

                current = &nextIt->second;
            }

            return nullptr;
        }

        // A dynamic render scale is a property of every display-sized target
        // (its frame occupies the [0, render) corner), not only of the node
        // targets ApplyRenderViewport configured. A target the pool re-creates
        // after a resize starts with no render viewport, and every node that
        // adopts it from here would draw full-size into what its readers treat
        // as the corner (#1526). So the resolve hands it the viewport in force.
        // Targets of any other size (shadow maps, half-resolution buffers, an
        // upscaler's band) are outside that contract and untouched.
        // The viewport in force is set in both directions: the corner below
        // 1.0, and cleared at 1.0 (a scale reset or a held scale), so a
        // pooled target no node owns never keeps an old corner.
        Ref<Framebuffer> framebuffer = m_PhysicalFramebuffers[handle.Index].FB;
        if (framebuffer)
        {
            const auto& spec = framebuffer->GetSpecification();
            if (spec.Width == m_PhysicalWidth && spec.Height == m_PhysicalHeight)
            {
                const bool scaled = GetEffectiveRenderScale() < 1.0f;
                const u32 wantW = scaled ? GetRenderWidth() : 0u;
                const u32 wantH = scaled ? GetRenderHeight() : 0u;
                if (framebuffer->GetRenderViewportWidth() != wantW || framebuffer->GetRenderViewportHeight() != wantH)
                    framebuffer->SetRenderViewportSize(wantW, wantH);
            }
        }
        return framebuffer;
    }

    u32 RenderGraph::ResolveBuffer(RGBufferHandle handle) const
    {
        EnsureResourceRegistryBuilt();

        if (!handle.IsValid() || handle.Index >= static_cast<sizet>(m_PhysicalBuffers.Num()))
            return 0;
        if (handle.Index >= static_cast<sizet>(m_BufferHandleSlots.Num()))
            return 0;
        const auto& slot = m_BufferHandleSlots[handle.Index];
        if (!slot.Alive || slot.Generation != handle.Generation)
            return 0;

        if (slot.IsPlaceholder && !slot.PlaceholderWarnedThisFrame)
        {
            OLO_CORE_WARN("RenderGraph: resolving placeholder buffer resource '{}' (reason: {})",
                          slot.Name.ToView(),
                          slot.PlaceholderReason.IsEmpty() ? std::string_view("unspecified") : slot.PlaceholderReason.ToView());
            slot.PlaceholderWarnedThisFrame = true;
        }

        // WriteNewVersion rename — resolve the source's physical, via the same
        // depth-capped iterative walk (see ResolveTexture for the full rationale).
        if (const auto aliasIt = m_VersionAliasTargets.find(slot.Name.ToView());
            aliasIt != m_VersionAliasTargets.end())
        {
            const FString* current = &aliasIt->second;
            for (u32 depth = 0; depth < kMaxVersionAliasDepth; ++depth)
            {
                const auto sourceIt = m_BufferHandlesByName.find(current->ToView());
                if (sourceIt == m_BufferHandlesByName.end() || !IsBufferHandleCurrent(sourceIt->second))
                    return 0;

                const auto nextIt = m_VersionAliasTargets.find(current->ToView());
                if (nextIt == m_VersionAliasTargets.end())
                    return ResolveBuffer(sourceIt->second);

                current = &nextIt->second;
            }

            return 0;
        }

        return m_PhysicalBuffers[handle.Index].BufferID;
    }

    RHI::ResourceHandle RenderGraph::ResolveBufferHandle(RGBufferHandle handle) const
    {
        EnsureResourceRegistryBuilt();

        if (!handle.IsValid() || handle.Index >= static_cast<sizet>(m_PhysicalBuffers.Num()))
            return {};
        if (handle.Index >= static_cast<sizet>(m_BufferHandleSlots.Num()))
            return {};
        const auto& slot = m_BufferHandleSlots[handle.Index];
        if (!slot.Alive || slot.Generation != handle.Generation)
            return {};

        // Deliberately does NOT re-emit the placeholder warning ResolveBuffer
        // logs: the two are asked back to back for the same resource by the
        // introspection tools, and warning twice per resource per frame would
        // bury the signal the warning exists to raise.

        // A WriteNewVersion rename is bookkeeping over the SAME physical
        // buffer, so walk to the source exactly as ResolveBuffer does —
        // iterative and depth-capped so a corrupt alias map cannot recurse the
        // stack to death.
        if (const auto aliasIt = m_VersionAliasTargets.find(slot.Name.ToView());
            aliasIt != m_VersionAliasTargets.end())
        {
            const FString* current = &aliasIt->second;
            for (u32 depth = 0; depth < kMaxVersionAliasDepth; ++depth)
            {
                const auto sourceIt = m_BufferHandlesByName.find(current->ToView());
                if (sourceIt == m_BufferHandlesByName.end() || !IsBufferHandleCurrent(sourceIt->second))
                    return {};

                const auto nextIt = m_VersionAliasTargets.find(current->ToView());
                if (nextIt == m_VersionAliasTargets.end())
                    return ResolveBufferHandle(sourceIt->second);

                current = &nextIt->second;
            }

            return {};
        }

        // An entry imported as a native id has no identity to give — same
        // contract as ResolveTextureHandle's tail.
        return m_PhysicalBuffers[handle.Index].Handle;
    }

    FString RenderGraph::GetResourceName(RGTextureHandle handle) const
    {
        if (!handle.IsValid() || handle.Index >= static_cast<sizet>(m_TextureHandleSlots.Num()))
            return {};

        const auto& slot = m_TextureHandleSlots[handle.Index];
        if (!slot.Alive || slot.Generation != handle.Generation)
            return {};

        return slot.Name;
    }

    FString RenderGraph::GetResourceName(RGFramebufferHandle handle) const
    {
        if (!handle.IsValid() || handle.Index >= static_cast<sizet>(m_FramebufferHandleSlots.Num()))
            return {};

        const auto& slot = m_FramebufferHandleSlots[handle.Index];
        if (!slot.Alive || slot.Generation != handle.Generation)
            return {};

        return slot.Name;
    }

    FString RenderGraph::GetResourceName(RGBufferHandle handle) const
    {
        if (!handle.IsValid() || handle.Index >= static_cast<sizet>(m_BufferHandleSlots.Num()))
            return {};

        const auto& slot = m_BufferHandleSlots[handle.Index];
        if (!slot.Alive || slot.Generation != handle.Generation)
            return {};

        return slot.Name;
    }

    void RenderGraph::ExtractTexture(RGTextureHandle handle, std::function<void(u32)> callback)
    {
        if (!handle.IsValid() || !callback)
            return;
        m_TextureExtracts.AddTail({ handle, std::move(callback) });
    }

    void RenderGraph::RegisterExternalTextureSink(RGTextureHandle sourceHandle,
                                                  const RHI::ResourceHandle texture,
                                                  const u32 width,
                                                  const u32 height,
                                                  bool* const validFlag)
    {
        if (!sourceHandle.IsValid())
            return;

        const auto sourceResource = GetResourceName(sourceHandle);
        if (sourceResource.IsEmpty())
            return;

        RegisterExternalTextureSink(sourceResource.ToView(), texture, width, height, 0u, validFlag);
    }

    void RenderGraph::RegisterExternalTextureSink(RGFramebufferHandle sourceHandle,
                                                  const RHI::ResourceHandle texture,
                                                  const u32 width,
                                                  const u32 height,
                                                  const u32 colorAttachmentIndex,
                                                  bool* const validFlag)
    {
        if (!sourceHandle.IsValid())
            return;

        const auto sourceResource = GetResourceName(sourceHandle);
        if (sourceResource.IsEmpty())
            return;

        RegisterExternalTextureSink(sourceResource.ToView(), texture, width, height, colorAttachmentIndex, validFlag);
    }

    void RenderGraph::RegisterExternalTextureSink(std::string_view sourceResource,
                                                  const RHI::ResourceHandle texture,
                                                  const u32 width,
                                                  const u32 height,
                                                  const u32 colorAttachmentIndex,
                                                  bool* const validFlag)
    {
        if (sourceResource.empty())
            return;

        const ExternalTextureSinkKey key{ .SourceResource = std::string(sourceResource), .ColorAttachmentIndex = colorAttachmentIndex };
        m_ExternalTextureSinks[key] = ExternalTextureSink{
            .Texture = texture,
            .Width = width,
            .Height = height,
            .ValidFlag = validFlag,
        };
        DeclareExternalTextureSink(sourceResource, colorAttachmentIndex);
        RefreshExternalTextureSinkContracts();
    }

    void RenderGraph::DeclareExternalTextureSink(std::string_view sourceResource,
                                                 const u32 colorAttachmentIndex)
    {
        if (sourceResource.empty())
            return;

        const auto existing = std::ranges::find_if(m_ExternalTextureSinkContracts,
                                                   [sourceResource, colorAttachmentIndex](const ExternalTextureSinkContract& contract)
                                                   {
                                                       return contract.SourceResource == sourceResource &&
                                                              contract.ColorAttachmentIndex == colorAttachmentIndex;
                                                   });
        if (existing != m_ExternalTextureSinkContracts.end())
            return;

        m_ExternalTextureSinkContracts.Add(ExternalTextureSinkContract{
            .SourceResource = std::string(sourceResource),
            .ColorAttachmentIndex = colorAttachmentIndex,
        });
    }

    void RenderGraph::RefreshExternalTextureSinkContracts()
    {
        if (m_ExternalTextureSinkContracts.IsEmpty())
            return;

        EnsureResourceRegistryBuilt();

        for (auto& contract : m_ExternalTextureSinkContracts)
        {
            contract.SourceKind = RGResourceHandle::Kind::Unknown;
            contract.SourceReachable = IsResourceReachableForExtraction(contract.SourceResource.ToView());

            if (const auto resourceIt = m_ResourceRegistry.find(contract.SourceResource);
                resourceIt != m_ResourceRegistry.end())
            {
                contract.SourceKind = resourceIt->second.Desc.Kind;
            }
        }
    }

    void RenderGraph::RegisterHistoryTextureSink(std::string_view historyResource,
                                                 const RHI::ResourceHandle texture,
                                                 const u32 width,
                                                 const u32 height,
                                                 bool* const validFlag)
    {
        if (historyResource.empty())
            return;

        m_HistoryTextureSinks[std::string(historyResource)] = HistoryTextureSink{
            .Texture = texture,
            .Width = width,
            .Height = height,
            .ValidFlag = validFlag,
        };
    }

    RenderGraph::TemporalHistoryBinding RenderGraph::AcquireTemporalHistory(
        const TemporalHistoryKey& key,
        TemporalHistoryDescriptor descriptor,
        const TemporalHistoryDependency dependencies,
        std::string_view debugName)
    {
        OLO_CORE_ASSERT(!debugName.empty(), "Typed temporal histories require a stable debug name");
        descriptor.Backend = CurrentTemporalHistoryBackend();
        const auto acquired = m_TemporalHistoryRegistry.Acquire(key, descriptor, dependencies, std::string(debugName));

        Ref<Texture2D> texture = m_TemporalHistoryRegistry.GetTexture(acquired.Token);
        if (!texture)
        {
            TextureSpecification specification;
            specification.Width = descriptor.Width;
            specification.Height = descriptor.Height;
            specification.Format = descriptor.Format;
            specification.GenerateMips = descriptor.MipLevels > 1;
            specification.MipLevels = descriptor.MipLevels;
            specification.Samples = descriptor.Samples;
            {
                const RendererMemoryOwnerScope memoryOwner("TemporalHistory", MemoryLifetime::History);
                texture = Texture2D::Create(specification);
            }
            if (texture)
                m_TemporalHistoryRegistry.SetTexture(acquired.Token, texture);
        }

        if (!texture)
            return { .Token = acquired.Token };

        m_HistoryTextureSinks[std::string(debugName)] = HistoryTextureSink{
            .Texture = texture->GetRHIHandle(),
            .Width = descriptor.Width,
            .Height = descriptor.Height,
            .Token = acquired.Token,
        };

        const bool valid = m_TemporalHistoryRegistry.IsValid(acquired.Token);
        if (!valid)
            return { .Token = acquired.Token };

        RGResourceDesc rgDescriptor;
        rgDescriptor.Kind = RGResourceHandle::Kind::Texture2D;
        rgDescriptor.Format = ToRGHistoryFormat(descriptor.Format);
        rgDescriptor.Width = descriptor.Width;
        rgDescriptor.Height = descriptor.Height;
        rgDescriptor.MipLevels = descriptor.MipLevels;
        rgDescriptor.Samples = descriptor.Samples;
        rgDescriptor.DebugName = debugName;
        return {
            .Token = acquired.Token,
            .Previous = ImportHistoryHandle(debugName, texture->GetRHIHandle(), rgDescriptor),
            .Valid = true,
        };
    }

    void RenderGraph::ExtractTemporalHistory(TemporalHistoryToken token, RGTextureHandle sourceHandle)
    {
        const std::string_view historyResource = m_TemporalHistoryRegistry.GetDebugName(token);
        if (!historyResource.empty())
            ExtractHistoryTexture(historyResource, sourceHandle);
    }

    void RenderGraph::ExtractTemporalHistory(TemporalHistoryToken token,
                                             RGFramebufferHandle sourceHandle,
                                             u32 colorAttachmentIndex)
    {
        const std::string_view historyResource = m_TemporalHistoryRegistry.GetDebugName(token);
        if (!historyResource.empty())
            ExtractHistoryTexture(historyResource, sourceHandle, colorAttachmentIndex);
    }

    u32 RenderGraph::InvalidateTemporalHistories(TemporalHistoryInvalidationCause cause,
                                                 std::optional<TemporalHistoryEffect> effect)
    {
        return m_TemporalHistoryRegistry.Invalidate(cause, effect);
    }

    bool RenderGraph::ReleaseTemporalHistory(const TemporalHistoryKey& key, TemporalHistoryInvalidationCause cause)
    {
        // Release first: the common call (a disabled tier, every frame) has
        // nothing to release and must not pay for the debug-name lookup.
        if (!m_TemporalHistoryRegistry.Release(key, cause))
            return false;
        const std::string_view debugName = m_TemporalHistoryRegistry.GetDebugName(m_TemporalHistoryRegistry.Find(key));
        if (!debugName.empty())
            m_HistoryTextureSinks.erase(std::string(debugName));
        return true;
    }

    void RenderGraph::BeginTemporalHistoryPopulate()
    {
        m_TemporalHistoryRegistry.BeginPopulate();
    }

    u32 RenderGraph::ReleaseUnacquiredTemporalHistories(TemporalHistoryInvalidationCause cause)
    {
        TArray<FString> released;
        const u32 count = m_TemporalHistoryRegistry.ReleaseUnacquired(cause, &released);
        for (const FString& name : released)
            m_HistoryTextureSinks.erase(name.ToStdString());
        return count;
    }

    bool RenderGraph::BeginTemporalLineage(const TemporalHistoryKey& key,
                                           TemporalHistoryDescriptor descriptor,
                                           const TemporalHistoryDependency dependencies,
                                           std::string_view debugName)
    {
        descriptor.Backend = CurrentTemporalHistoryBackend();
        const auto acquired =
            m_TemporalHistoryRegistry.AcquireExternal(key, descriptor, dependencies, std::string(debugName));
        return m_TemporalHistoryRegistry.IsValid(acquired.Token);
    }

    void RenderGraph::EndTemporalLineage(const TemporalHistoryKey& key, const bool produced)
    {
        const TemporalHistoryToken token = m_TemporalHistoryRegistry.Find(key);
        if (produced)
            (void)m_TemporalHistoryRegistry.MarkProduced(token);
        else
            (void)m_TemporalHistoryRegistry.MarkCopyFailed(token); // nothing written: the lineage breaks here
    }

    void RenderGraph::RefreshHistorySinkTokens()
    {
        for (auto& [historyResource, sink] : m_HistoryTextureSinks)
        {
            (void)historyResource;
            if (!sink.Token.IsValid())
                continue;
            const TemporalHistoryToken current = m_TemporalHistoryRegistry.Current(sink.Token);
            if (!current.IsValid() || current == sink.Token)
                continue;
            const Ref<Texture2D> texture = m_TemporalHistoryRegistry.GetTexture(current);
            if (texture && texture->GetRHIHandle() == sink.Texture)
                sink.Token = current;
        }
    }

    void RenderGraph::DeclareHistoryTextureExtraction(std::string_view historyResource,
                                                      std::string_view sourceResource,
                                                      const TemporalHistoryContract::SourceKind kind,
                                                      const u32 colorAttachmentIndex)
    {
        if (historyResource.empty() || sourceResource.empty())
            return;

        const auto existing = std::ranges::find_if(m_TemporalHistoryContracts,
                                                   [historyResource, sourceResource, kind, colorAttachmentIndex](const TemporalHistoryContract& contract)
                                                   {
                                                       return contract.HistoryResource == historyResource &&
                                                              contract.SourceResource == sourceResource &&
                                                              contract.Kind == kind &&
                                                              contract.ColorAttachmentIndex == colorAttachmentIndex;
                                                   });
        if (existing != m_TemporalHistoryContracts.end())
            return;

        m_TemporalHistoryContracts.Add(TemporalHistoryContract{
            .HistoryResource = std::string(historyResource),
            .SourceResource = std::string(sourceResource),
            .Kind = kind,
            .ColorAttachmentIndex = colorAttachmentIndex,
        });
    }

    void RenderGraph::RefreshTemporalHistoryContracts()
    {
        for (auto& contract : m_TemporalHistoryContracts)
        {
            contract.HistoryImported = HasHistoryTextureSink(contract.HistoryResource.ToView()) ||
                                       IsHistoryTextureResource(contract.HistoryResource.ToView());
            contract.SourceReachable = IsResourceReachableForExtraction(contract.SourceResource.ToView());
        }
    }

    void RenderGraph::ExtractHistoryTexture(std::string_view historyResource,
                                            RGTextureHandle sourceHandle)
    {
        if (!sourceHandle.IsValid() || historyResource.empty())
            return;

        const auto sourceResource = std::string(GetResourceName(sourceHandle));
        DeclareHistoryTextureExtraction(historyResource,
                                        sourceResource,
                                        TemporalHistoryContract::SourceKind::Texture);
        RefreshTemporalHistoryContracts();
    }

    void RenderGraph::ExtractHistoryTexture(std::string_view historyResource,
                                            RGTextureHandle sourceHandle,
                                            std::function<void(u32)> callback)
    {
        if (!sourceHandle.IsValid() || !callback || historyResource.empty())
            return;

        const auto sourceResource = std::string(GetResourceName(sourceHandle));
        DeclareHistoryTextureExtraction(historyResource,
                                        sourceResource,
                                        TemporalHistoryContract::SourceKind::Texture);
        RefreshTemporalHistoryContracts();
        m_HistoryTextureExtracts.AddTail(HistoryTextureExtract{
            .HistoryResource = std::string(historyResource),
            .Kind = HistoryTextureExtract::SourceKind::Texture,
            .SourceTextureHandle = sourceHandle,
            .Callback = std::move(callback),
        });
    }

    void RenderGraph::ExtractHistoryTexture(std::string_view historyResource,
                                            RGFramebufferHandle sourceHandle,
                                            const u32 colorAttachmentIndex)
    {
        if (!sourceHandle.IsValid() || historyResource.empty())
            return;

        const auto sourceResource = std::string(GetResourceName(sourceHandle));
        DeclareHistoryTextureExtraction(historyResource,
                                        sourceResource,
                                        TemporalHistoryContract::SourceKind::Framebuffer,
                                        colorAttachmentIndex);
        RefreshTemporalHistoryContracts();
    }

    void RenderGraph::ExtractHistoryTexture(std::string_view historyResource,
                                            RGFramebufferHandle sourceHandle,
                                            std::function<void(u32)> callback,
                                            const u32 colorAttachmentIndex)
    {
        if (!sourceHandle.IsValid() || !callback || historyResource.empty())
            return;

        const auto sourceResource = std::string(GetResourceName(sourceHandle));
        DeclareHistoryTextureExtraction(historyResource,
                                        sourceResource,
                                        TemporalHistoryContract::SourceKind::Framebuffer,
                                        colorAttachmentIndex);
        RefreshTemporalHistoryContracts();
        m_HistoryTextureExtracts.AddTail(HistoryTextureExtract{
            .HistoryResource = std::string(historyResource),
            .Kind = HistoryTextureExtract::SourceKind::Framebuffer,
            .SourceFramebufferHandle = sourceHandle,
            .ColorAttachmentIndex = colorAttachmentIndex,
            .Callback = std::move(callback),
        });
    }

    void RenderGraph::ExtractFramebuffer(RGFramebufferHandle handle,
                                         std::function<void(Ref<Framebuffer>)> callback)
    {
        if (!handle.IsValid() || !callback)
            return;
        m_FramebufferExtracts.AddTail({ handle, std::move(callback) });
    }

    void RenderGraph::FlushExtractions()
    {
        OLO_PROFILE_FUNCTION();

        auto diagnoseExtractionResource = [this](std::string_view resourceName, std::string_view passName) -> bool
        {
            if (resourceName.empty())
            {
                m_BarrierDiagnostics.Add(BarrierDiagnostic{
                    .Kind = BarrierDiagnosticKind::StaleExtractionHandle,
                    .PassName = std::string(passName),
                    .Resource = {},
                    .Message = "Extraction requested with stale or invalid handle",
                });
                return false;
            }

            if (IsResourceReachableForExtraction(resourceName))
                return true;

            m_BarrierDiagnostics.Add(BarrierDiagnostic{
                .Kind = BarrierDiagnosticKind::ExtractionOfCulledResource,
                .PassName = std::string(passName),
                .Resource = std::string(resourceName),
                .Message = "Extraction requested for resource produced only by culled/unreachable passes",
            });
            return false;
        };

        for (auto& [historyResource, sink] : m_HistoryTextureSinks)
        {
            (void)historyResource;
            if (sink.ValidFlag)
                *sink.ValidFlag = false;
            if (sink.Token.IsValid())
                m_TemporalHistoryRegistry.MarkCopyFailed(sink.Token);
        }

        for (const auto& contract : m_TemporalHistoryContracts)
        {
            const auto sinkIt = m_HistoryTextureSinks.find(contract.HistoryResource);
            if (sinkIt == m_HistoryTextureSinks.end())
                continue;

            auto& sink = sinkIt->second;
            if (!sink.Texture.IsValid() || sink.Width == 0 || sink.Height == 0)
                continue;

            if (!diagnoseExtractionResource(contract.SourceResource.ToView(), "<history-sink>"))
                continue;

            RHI::ResourceHandle sourceTexture{};
            if (contract.Kind == TemporalHistoryContract::SourceKind::Texture)
            {
                const auto sourceHandle = GetTextureHandle(contract.SourceResource.ToView());
                if (!sourceHandle.IsValid() || !IsTextureHandleCurrent(sourceHandle))
                {
                    m_BarrierDiagnostics.Add(BarrierDiagnostic{
                        .Kind = BarrierDiagnosticKind::StaleExtractionHandle,
                        .PassName = "<history-sink>",
                        .Resource = std::string(contract.SourceResource),
                        .Message = "History sink requested with stale or invalid source texture handle",
                    });
                    continue;
                }

                sourceTexture = ResolveTextureHandle(sourceHandle);
            }
            else
            {
                const auto sourceHandle = GetFramebufferHandle(contract.SourceResource.ToView());
                if (!sourceHandle.IsValid() || !IsFramebufferHandleCurrent(sourceHandle))
                {
                    m_BarrierDiagnostics.Add(BarrierDiagnostic{
                        .Kind = BarrierDiagnosticKind::StaleExtractionHandle,
                        .PassName = "<history-sink>",
                        .Resource = std::string(contract.SourceResource),
                        .Message = "History sink requested with stale or invalid source framebuffer handle",
                    });
                    continue;
                }

                if (auto sourceFramebuffer = ResolveFramebuffer(sourceHandle))
                    sourceTexture = sourceFramebuffer->GetColorAttachmentHandle(contract.ColorAttachmentIndex);
            }

            if (!sourceTexture.IsValid())
                continue;

            RenderCommand::CopyImageSubData(sourceTexture, RendererAPI::TextureTargetType::Texture2D,
                                            sink.Texture, RendererAPI::TextureTargetType::Texture2D,
                                            sink.Width, sink.Height);
            if (sink.ValidFlag)
                *sink.ValidFlag = true;
            if (sink.Token.IsValid())
                m_TemporalHistoryRegistry.MarkProduced(sink.Token);
        }

        for (const auto& [sinkKey, sink] : m_ExternalTextureSinks)
        {
            if (sink.ValidFlag)
                *sink.ValidFlag = false;

            if (!sink.Texture.IsValid() || sink.Width == 0 || sink.Height == 0)
                continue;

            if (!diagnoseExtractionResource(sinkKey.SourceResource.ToView(), "<external-sink>"))
                continue;

            RHI::ResourceHandle sourceTexture{};
            if (const auto textureHandle = GetTextureHandle(sinkKey.SourceResource.ToView());
                textureHandle.IsValid() && IsTextureHandleCurrent(textureHandle))
            {
                sourceTexture = ResolveTextureHandle(textureHandle);
            }
            else if (const auto framebufferHandle = GetFramebufferHandle(sinkKey.SourceResource.ToView());
                     framebufferHandle.IsValid() && IsFramebufferHandleCurrent(framebufferHandle))
            {
                if (auto sourceFramebuffer = ResolveFramebuffer(framebufferHandle))
                    sourceTexture = sourceFramebuffer->GetColorAttachmentHandle(sinkKey.ColorAttachmentIndex);
            }
            else
            {
                m_BarrierDiagnostics.Add(BarrierDiagnostic{
                    .Kind = BarrierDiagnosticKind::StaleExtractionHandle,
                    .PassName = "<external-sink>",
                    .Resource = sinkKey.SourceResource,
                    .Message = "External texture sink requested with stale or invalid source handle",
                });
                continue;
            }

            if (!sourceTexture.IsValid())
                continue;

            RenderCommand::CopyImageSubData(sourceTexture, RendererAPI::TextureTargetType::Texture2D,
                                            sink.Texture, RendererAPI::TextureTargetType::Texture2D,
                                            sink.Width, sink.Height);
            if (sink.ValidFlag)
                *sink.ValidFlag = true;
        }

        for (auto* node = m_TextureExtracts.GetHead(); node; node = node->GetNextNode())
        {
            const auto& extract = node->GetValue();
            if (!IsTextureHandleCurrent(extract.Handle))
            {
                m_BarrierDiagnostics.Add(BarrierDiagnostic{
                    .Kind = BarrierDiagnosticKind::StaleExtractionHandle,
                    .PassName = "<extract-texture>",
                    .Resource = {},
                    .Message = "Extraction requested with stale or invalid texture handle",
                });
                continue;
            }

            if (const auto resourceName = GetResourceName(extract.Handle); !diagnoseExtractionResource(resourceName.ToView(), "<extract-texture>"))
                continue;
            extract.Callback(ResolveTexture(extract.Handle));
        }

        for (auto* node = m_HistoryTextureExtracts.GetHead(); node; node = node->GetNextNode())
        {
            const auto& extract = node->GetValue();
            FString sourceResource;
            u32 sourceTextureID = 0;

            if (extract.Kind == HistoryTextureExtract::SourceKind::Texture)
            {
                if (!IsTextureHandleCurrent(extract.SourceTextureHandle))
                {
                    m_BarrierDiagnostics.Add(BarrierDiagnostic{
                        .Kind = BarrierDiagnosticKind::StaleExtractionHandle,
                        .PassName = "<extract-history>",
                        .Resource = {},
                        .Message = "History extraction requested with stale or invalid source handle",
                    });
                    continue;
                }

                sourceResource = GetResourceName(extract.SourceTextureHandle);
                sourceTextureID = ResolveTexture(extract.SourceTextureHandle);
            }
            else
            {
                if (!IsFramebufferHandleCurrent(extract.SourceFramebufferHandle))
                {
                    m_BarrierDiagnostics.Add(BarrierDiagnostic{
                        .Kind = BarrierDiagnosticKind::StaleExtractionHandle,
                        .PassName = "<extract-history>",
                        .Resource = {},
                        .Message = "History extraction requested with stale or invalid source handle",
                    });
                    continue;
                }

                sourceResource = GetResourceName(extract.SourceFramebufferHandle);
                if (auto sourceFramebuffer = ResolveFramebuffer(extract.SourceFramebufferHandle))
                    sourceTextureID = sourceFramebuffer->GetColorAttachmentRendererID(extract.ColorAttachmentIndex);
            }

            if (!diagnoseExtractionResource(sourceResource.ToView(), "<extract-history>"))
                continue;
            if (!IsHistoryTextureResource(extract.HistoryResource.ToView()))
            {
                m_BarrierDiagnostics.Add(BarrierDiagnostic{
                    .Kind = BarrierDiagnosticKind::InvalidHistoryContract,
                    .PassName = "<extract-history>",
                    .Resource = extract.HistoryResource,
                    .Message = "History extraction requested for resource that was not imported via ImportHistory",
                });
                continue;
            }

            extract.Callback(sourceTextureID);
        }

        for (auto* node = m_FramebufferExtracts.GetHead(); node; node = node->GetNextNode())
        {
            const auto& extract = node->GetValue();
            if (!IsFramebufferHandleCurrent(extract.Handle))
            {
                m_BarrierDiagnostics.Add(BarrierDiagnostic{
                    .Kind = BarrierDiagnosticKind::StaleExtractionHandle,
                    .PassName = "<extract-framebuffer>",
                    .Resource = {},
                    .Message = "Extraction requested with stale or invalid framebuffer handle",
                });
                continue;
            }

            if (const auto resourceName = GetResourceName(extract.Handle); !diagnoseExtractionResource(resourceName.ToView(), "<extract-framebuffer>"))
                continue;
            extract.Callback(ResolveFramebuffer(extract.Handle));
        }

        m_TextureExtracts.Empty();
        m_HistoryTextureExtracts.Empty();
        m_FramebufferExtracts.Empty();
    }

    // -------------------------------------------------------------------
    // Transient resource allocation (builder support)
    // -------------------------------------------------------------------

    RGTextureHandle RenderGraph::AllocateTransientTextureHandle(std::string_view name, const RGResourceDesc& desc)
    {
        const auto stableName = std::string(name);
        const auto refreshLatestVersionLookup = [this, &stableName](const RGTextureHandle handle)
        {
            if (HasExplicitVersionQualifier(stableName))
                m_LatestTextureHandlesByBaseName[std::string(GetVersionLookupBaseName(stableName))] = handle;
        };

        auto transientDesc = desc;
        transientDesc.Imported = false;
        if (transientDesc.Kind == RGResourceHandle::Kind::Unknown)
            transientDesc.Kind = RGResourceHandle::Kind::Texture2D;
        if (transientDesc.DebugName.IsEmpty())
            transientDesc.DebugName = stableName;

        m_TransientResourceDescs[stableName] = transientDesc;
        m_ResourceRegistryDirty = true;
        if (const u32 nameId = m_ResourceNames.Find(stableName); nameId != 0u)
            m_ExternallyBackedTransientTextures.erase(nameId);

        if (const auto existingIt = m_TextureHandlesByName.find(stableName);
            existingIt != m_TextureHandlesByName.end() &&
            existingIt->second.Index < static_cast<sizet>(m_TextureHandleSlots.Num()))
        {
            auto& slot = m_TextureHandleSlots[existingIt->second.Index];
            if (slot.Generation == 0)
                slot.Generation = 1;

            slot.Alive = true;
            slot.Name = stableName;
            slot.IsPlaceholder = false;
            slot.PlaceholderReason.Reset();
            slot.PlaceholderWarnedThisFrame = false;

            const auto freeIt = std::ranges::find(m_FreeTextureHandleIndices,
                                                  existingIt->second.Index);
            if (freeIt != m_FreeTextureHandleIndices.end())
                m_FreeTextureHandleIndices.RemoveAt(freeIt - m_FreeTextureHandleIndices.begin(), 1, EAllowShrinking::No);

            if (existingIt->second.Index >= static_cast<sizet>(m_PhysicalTextures.Num()))
                m_PhysicalTextures.SetNum(static_cast<i64>(static_cast<sizet>(existingIt->second.Index) + 1u), EAllowShrinking::No);

            const RGTextureHandle handle{ existingIt->second.Index, slot.Generation };
            existingIt->second = handle;
            refreshLatestVersionLookup(handle);
            return handle;
        }

        if (m_FreeTextureHandleIndices.IsEmpty())
        {
            u32 index = static_cast<u32>(static_cast<sizet>(m_TextureHandleSlots.Num()));
            m_TextureHandleSlots.Emplace();
            m_TextureHandleSlots[index].Alive = true;
            m_TextureHandleSlots[index].Name = stableName;
            m_TextureHandleSlots[index].IsPlaceholder = false;
            m_TextureHandleSlots[index].PlaceholderReason.Reset();
            m_TextureHandleSlots[index].PlaceholderWarnedThisFrame = false;
            m_PhysicalTextures.Emplace();
            const RGTextureHandle handle{ index, static_cast<u32>(m_TextureHandleSlots[index].Generation) };
            m_TextureHandlesByName[stableName] = handle;
            refreshLatestVersionLookup(handle);
            return handle;
        }

        u32 index = m_FreeTextureHandleIndices.Last();
        m_FreeTextureHandleIndices.Pop(EAllowShrinking::No);
        auto& slot = m_TextureHandleSlots[index];
        // Free-list reuse hands this slot to a DIFFERENT resource — bump the
        // generation locally so stale cached handles fail their generation
        // check instead of silently resolving to the new occupant.
        ++slot.Generation;
        if (slot.Generation == 0)
            slot.Generation = 1;
        slot.Alive = true;
        slot.Name = stableName;
        slot.IsPlaceholder = false;
        slot.PlaceholderReason.Reset();
        slot.PlaceholderWarnedThisFrame = false;
        if (index >= static_cast<sizet>(m_PhysicalTextures.Num()))
            m_PhysicalTextures.SetNum(static_cast<i64>(static_cast<sizet>(index) + 1u), EAllowShrinking::No);

        const RGTextureHandle handle{ index, slot.Generation };
        m_TextureHandlesByName[stableName] = handle;
        refreshLatestVersionLookup(handle);
        return handle;
    }

    RGTextureHandle RenderGraph::DeclareTransientTexture(std::string_view name, const RGResourceDesc& desc)
    {
        return AllocateTransientTextureHandle(name, desc);
    }

    RGTextureHandle RenderGraph::DeclareTransientTexture(std::string_view name,
                                                         const RGResourceDesc& desc,
                                                         const u32 backingTextureID,
                                                         const RHI::ResourceHandle backingTexture)
    {
        if (backingTextureID == 0 && !backingTexture.IsValid())
            return DeclareTransientTexture(name, desc);

        auto handle = AllocateTransientTextureHandle(name, desc);
        if (!handle.IsValid())
            return handle;

        const auto stableName = std::string(name);
        m_ExternallyBackedTransientTextures.insert(m_ResourceNames.Intern(stableName));

        if (handle.Index >= static_cast<sizet>(m_PhysicalTextures.Num()))
            m_PhysicalTextures.SetNum(static_cast<i64>(static_cast<sizet>(handle.Index) + 1u), EAllowShrinking::No);

        auto& physicalTexture = m_PhysicalTextures[handle.Index];
        physicalTexture.TextureID = backingTextureID;
        physicalTexture.Handle = backingTexture;
        physicalTexture.IsHistory = false;
        return handle;
    }

    RGFramebufferHandle RenderGraph::AllocateTransientFramebufferHandle(std::string_view name, const RGResourceDesc& desc)
    {
        const auto stableName = std::string(name);
        const auto refreshLatestVersionLookup = [this, &stableName](const RGFramebufferHandle handle)
        {
            if (HasExplicitVersionQualifier(stableName))
                m_LatestFramebufferHandlesByBaseName[std::string(GetVersionLookupBaseName(stableName))] = handle;
        };

        auto transientDesc = desc;
        transientDesc.Imported = false;
        if (transientDesc.Kind == RGResourceHandle::Kind::Unknown)
            transientDesc.Kind = RGResourceHandle::Kind::Framebuffer;
        if (transientDesc.DebugName.IsEmpty())
            transientDesc.DebugName = stableName;

        m_TransientResourceDescs[stableName] = transientDesc;
        m_ResourceRegistryDirty = true;
        if (const u32 nameId = m_ResourceNames.Find(stableName); nameId != 0u)
            m_ExternallyBackedTransientFramebuffers.erase(nameId);

        if (const auto existingIt = m_FramebufferHandlesByName.find(stableName);
            existingIt != m_FramebufferHandlesByName.end() &&
            existingIt->second.Index < static_cast<sizet>(m_FramebufferHandleSlots.Num()))
        {
            auto& slot = m_FramebufferHandleSlots[existingIt->second.Index];
            if (slot.Generation == 0)
                slot.Generation = 1;

            slot.Alive = true;
            slot.Name = stableName;
            slot.IsPlaceholder = false;
            slot.PlaceholderReason.Reset();
            slot.PlaceholderWarnedThisFrame = false;

            const auto freeIt = std::ranges::find(m_FreeFramebufferHandleIndices,
                                                  existingIt->second.Index);
            if (freeIt != m_FreeFramebufferHandleIndices.end())
                m_FreeFramebufferHandleIndices.RemoveAt(freeIt - m_FreeFramebufferHandleIndices.begin(), 1, EAllowShrinking::No);

            if (existingIt->second.Index >= static_cast<sizet>(m_PhysicalFramebuffers.Num()))
                m_PhysicalFramebuffers.SetNum(static_cast<i64>(static_cast<sizet>(existingIt->second.Index) + 1u), EAllowShrinking::No);

            const RGFramebufferHandle handle{ existingIt->second.Index, slot.Generation };
            existingIt->second = handle;
            refreshLatestVersionLookup(handle);
            return handle;
        }

        if (m_FreeFramebufferHandleIndices.IsEmpty())
        {
            u32 index = static_cast<u32>(static_cast<sizet>(m_FramebufferHandleSlots.Num()));
            m_FramebufferHandleSlots.Emplace();
            m_FramebufferHandleSlots[index].Alive = true;
            m_FramebufferHandleSlots[index].Name = stableName;
            m_FramebufferHandleSlots[index].IsPlaceholder = false;
            m_FramebufferHandleSlots[index].PlaceholderReason.Reset();
            m_FramebufferHandleSlots[index].PlaceholderWarnedThisFrame = false;
            m_PhysicalFramebuffers.Emplace();
            const RGFramebufferHandle handle{ index, static_cast<u32>(m_FramebufferHandleSlots[index].Generation) };
            m_FramebufferHandlesByName[stableName] = handle;
            refreshLatestVersionLookup(handle);
            return handle;
        }

        u32 index = m_FreeFramebufferHandleIndices.Last();
        m_FreeFramebufferHandleIndices.Pop(EAllowShrinking::No);
        auto& slot = m_FramebufferHandleSlots[index];
        // Free-list reuse hands this slot to a DIFFERENT resource — bump the
        // generation locally so stale cached handles fail their generation
        // check instead of silently resolving to the new occupant.
        ++slot.Generation;
        if (slot.Generation == 0)
            slot.Generation = 1;
        slot.Alive = true;
        slot.Name = stableName;
        slot.IsPlaceholder = false;
        slot.PlaceholderReason.Reset();
        slot.PlaceholderWarnedThisFrame = false;
        if (index >= static_cast<sizet>(m_PhysicalFramebuffers.Num()))
            m_PhysicalFramebuffers.SetNum(static_cast<i64>(static_cast<sizet>(index) + 1u), EAllowShrinking::No);

        const RGFramebufferHandle handle{ index, slot.Generation };
        m_FramebufferHandlesByName[stableName] = handle;
        refreshLatestVersionLookup(handle);
        return handle;
    }

    RGFramebufferHandle RenderGraph::DeclareTransientFramebuffer(std::string_view name, const RGResourceDesc& desc)
    {
        return AllocateTransientFramebufferHandle(name, desc);
    }

    RGFramebufferHandle RenderGraph::DeclareTransientFramebuffer(std::string_view name,
                                                                 const RGResourceDesc& desc,
                                                                 const Ref<Framebuffer>& backingFramebuffer)
    {
        if (!backingFramebuffer)
            return DeclareTransientFramebuffer(name, desc);

        auto handle = AllocateTransientFramebufferHandle(name, desc);
        if (!handle.IsValid())
            return handle;

        const auto stableName = std::string(name);
        m_ExternallyBackedTransientFramebuffers.insert(m_ResourceNames.Intern(stableName));

        if (handle.Index >= static_cast<sizet>(m_PhysicalFramebuffers.Num()))
            m_PhysicalFramebuffers.SetNum(static_cast<i64>(static_cast<sizet>(handle.Index) + 1u), EAllowShrinking::No);

        m_PhysicalFramebuffers[handle.Index].FB = backingFramebuffer;
        return handle;
    }

    RGBufferHandle RenderGraph::AllocateTransientBufferHandle(std::string_view name, const RGResourceDesc& desc)
    {
        const auto stableName = std::string(name);
        const auto refreshLatestVersionLookup = [this, &stableName](const RGBufferHandle handle)
        {
            if (HasExplicitVersionQualifier(stableName))
                m_LatestBufferHandlesByBaseName[std::string(GetVersionLookupBaseName(stableName))] = handle;
        };

        auto transientDesc = desc;
        transientDesc.Imported = false;
        if (transientDesc.Kind == RGResourceHandle::Kind::Unknown)
            transientDesc.Kind = RGResourceHandle::Kind::StorageBuffer;
        if (transientDesc.DebugName.IsEmpty())
            transientDesc.DebugName = stableName;

        m_TransientResourceDescs[stableName] = transientDesc;
        m_ResourceRegistryDirty = true;

        if (const auto existingIt = m_BufferHandlesByName.find(stableName);
            existingIt != m_BufferHandlesByName.end() &&
            existingIt->second.Index < static_cast<sizet>(m_BufferHandleSlots.Num()))
        {
            auto& slot = m_BufferHandleSlots[existingIt->second.Index];
            if (slot.Generation == 0)
                slot.Generation = 1;

            slot.Alive = true;
            slot.Name = stableName;
            slot.IsPlaceholder = false;
            slot.PlaceholderReason.Reset();
            slot.PlaceholderWarnedThisFrame = false;

            const auto freeIt = std::ranges::find(m_FreeBufferHandleIndices,
                                                  existingIt->second.Index);
            if (freeIt != m_FreeBufferHandleIndices.end())
                m_FreeBufferHandleIndices.RemoveAt(freeIt - m_FreeBufferHandleIndices.begin(), 1, EAllowShrinking::No);

            if (existingIt->second.Index >= static_cast<sizet>(m_PhysicalBuffers.Num()))
                m_PhysicalBuffers.SetNum(static_cast<i64>(static_cast<sizet>(existingIt->second.Index) + 1u), EAllowShrinking::No);

            const RGBufferHandle handle{ existingIt->second.Index, slot.Generation };
            existingIt->second = handle;
            refreshLatestVersionLookup(handle);
            return handle;
        }

        if (m_FreeBufferHandleIndices.IsEmpty())
        {
            u32 index = static_cast<u32>(static_cast<sizet>(m_BufferHandleSlots.Num()));
            m_BufferHandleSlots.Emplace();
            m_BufferHandleSlots[index].Alive = true;
            m_BufferHandleSlots[index].Name = stableName;
            m_BufferHandleSlots[index].IsPlaceholder = false;
            m_BufferHandleSlots[index].PlaceholderReason.Reset();
            m_BufferHandleSlots[index].PlaceholderWarnedThisFrame = false;
            m_PhysicalBuffers.Emplace();
            const RGBufferHandle handle{ index, static_cast<u32>(m_BufferHandleSlots[index].Generation) };
            m_BufferHandlesByName[stableName] = handle;
            refreshLatestVersionLookup(handle);
            return handle;
        }

        u32 index = m_FreeBufferHandleIndices.Last();
        m_FreeBufferHandleIndices.Pop(EAllowShrinking::No);
        auto& slot = m_BufferHandleSlots[index];
        // Free-list reuse hands this slot to a DIFFERENT resource — bump the
        // generation locally so stale cached handles fail their generation
        // check instead of silently resolving to the new occupant.
        ++slot.Generation;
        if (slot.Generation == 0)
            slot.Generation = 1;
        slot.Alive = true;
        slot.Name = stableName;
        slot.IsPlaceholder = false;
        slot.PlaceholderReason.Reset();
        slot.PlaceholderWarnedThisFrame = false;
        if (index >= static_cast<sizet>(m_PhysicalBuffers.Num()))
            m_PhysicalBuffers.SetNum(static_cast<i64>(static_cast<sizet>(index) + 1u), EAllowShrinking::No);

        const RGBufferHandle handle{ index, slot.Generation };
        m_BufferHandlesByName[stableName] = handle;
        refreshLatestVersionLookup(handle);
        return handle;
    }

    RGResourceDesc RenderGraph::BuildVersionedResourceDesc(std::string_view sourceResource,
                                                           const RGResourceHandle::Kind fallbackKind,
                                                           std::string_view versionedName) const
    {
        const auto sourceName = std::string(sourceResource);
        const auto debugName = std::string(versionedName);

        const auto cloneDesc = [&debugName, fallbackKind](const RGResourceDesc& sourceDesc)
        {
            auto clonedDesc = sourceDesc;
            clonedDesc.Imported = false;
            clonedDesc.IsPlaceholder = false;
            clonedDesc.PlaceholderReason.Reset();
            clonedDesc.DebugName = debugName;
            if (clonedDesc.Kind == RGResourceHandle::Kind::Unknown)
                clonedDesc.Kind = fallbackKind;
            return clonedDesc;
        };

        if (const auto transientIt = m_TransientResourceDescs.find(sourceName);
            transientIt != m_TransientResourceDescs.end())
        {
            return cloneDesc(transientIt->second);
        }

        if (const auto importedIt = m_ImportedResources.find(sourceName);
            importedIt != m_ImportedResources.end())
        {
            return cloneDesc(importedIt->second);
        }

        EnsureResourceRegistryBuilt();
        if (const auto registeredIt = m_ResourceRegistry.find(sourceName);
            registeredIt != m_ResourceRegistry.end())
        {
            return cloneDesc(registeredIt->second.Desc);
        }

        auto desc = RGResourceDesc::FromHandleKind(fallbackKind, versionedName);
        desc.Imported = false;
        return desc;
    }

    std::span<const RenderGraph::ResourceInfo> RenderGraph::GetRegisteredResources() const
    {
        EnsureResourceRegistryBuilt();
        return { m_RegisteredResources.GetData(), static_cast<sizet>(m_RegisteredResources.Num()) };
    }

    RenderGraph::TransientDebugFlags RenderGraph::GetTransientDebugFlags()
    {
        TransientDebugFlags flags;
        flags.PoisonTransients = IsTransientPoisonEnabled();
        flags.DisableAliasing = IsTransientAliasingDisabled();
        return flags;
    }

    void RenderGraph::SetTransientDebugFlags(const TransientDebugFlags& flags)
    {
        // The registry's setters seed before storing, so a Set that only means
        // to change one flag cannot have the other silently overwritten by a
        // later lazy environment read.
        Levers::SetPoisonTransients(flags.PoisonTransients);
        Levers::SetDisableTransientAliasing(flags.DisableAliasing);
        OLO_CORE_WARN("RenderGraph transient debug mode set at runtime: poison={}, aliasing disabled={}",
                      flags.PoisonTransients, flags.DisableAliasing);
    }

    std::string_view RenderGraph::PoisonColorNameForResource(std::string_view resourceName)
    {
        return PoisonPaletteEntry(resourceName).Name;
    }

    const RenderGraph::ResourceInfo* RenderGraph::FindRegisteredResource(std::string_view name) const
    {
        EnsureResourceRegistryBuilt();

        if (auto it = m_ResourceRegistry.find(std::string(name)); it != m_ResourceRegistry.end())
            return &it->second;

        return nullptr;
    }

    RGTextureHandle RenderGraph::GetTextureHandle(std::string_view name) const
    {
        EnsureResourceRegistryBuilt();

        // Transparent lookups: pass `name` (string_view) directly into the
        // transparent map — no per-call std::string construction.
        if (!HasExplicitVersionQualifier(name))
        {
            if (const auto versionIt = m_LatestTextureHandlesByBaseName.find(name);
                versionIt != m_LatestTextureHandlesByBaseName.end() && IsTextureHandleCurrent(versionIt->second))
            {
                return versionIt->second;
            }
        }

        if (auto it = m_TextureHandlesByName.find(name); it != m_TextureHandlesByName.end())
            return it->second;

        // Base-name alias fallback: re-resolve through the target name so
        // the caller picks up the latest version of whichever upstream is
        // active this frame. One-hop only (alias targets are stored as
        // canonical base names; chained aliasing isn't required).
        if (const u32 nameId = m_ResourceNames.Find(name); nameId != 0u)
        {
            if (const auto aliasIt = m_TextureBaseNameAliases.find(nameId);
                aliasIt != m_TextureBaseNameAliases.end() && aliasIt->second != nameId)
            {
                return GetTextureHandle(m_ResourceNames.NameOf(aliasIt->second).ToView());
            }
        }

        return {};
    }

    RGBufferHandle RenderGraph::GetBufferHandle(std::string_view name) const
    {
        EnsureResourceRegistryBuilt();

        if (!HasExplicitVersionQualifier(name))
        {
            if (const auto versionIt = m_LatestBufferHandlesByBaseName.find(name);
                versionIt != m_LatestBufferHandlesByBaseName.end() && IsBufferHandleCurrent(versionIt->second))
            {
                return versionIt->second;
            }
        }

        if (auto it = m_BufferHandlesByName.find(name); it != m_BufferHandlesByName.end())
            return it->second;

        return {};
    }

    RGFramebufferHandle RenderGraph::GetFramebufferHandle(std::string_view name) const
    {
        EnsureResourceRegistryBuilt();

        if (!HasExplicitVersionQualifier(name))
        {
            if (const auto versionIt = m_LatestFramebufferHandlesByBaseName.find(name);
                versionIt != m_LatestFramebufferHandlesByBaseName.end() && IsFramebufferHandleCurrent(versionIt->second))
            {
                return versionIt->second;
            }
        }

        if (auto it = m_FramebufferHandlesByName.find(name); it != m_FramebufferHandlesByName.end())
            return it->second;

        // Base-name alias fallback (see GetTextureHandle for rationale).
        if (const u32 nameId = m_ResourceNames.Find(name); nameId != 0u)
        {
            if (const auto aliasIt = m_FramebufferBaseNameAliases.find(nameId);
                aliasIt != m_FramebufferBaseNameAliases.end() && aliasIt->second != nameId)
            {
                return GetFramebufferHandle(m_ResourceNames.NameOf(aliasIt->second).ToView());
            }
        }

        return {};
    }

    void RenderGraph::RegisterTextureAlias(std::string_view aliasName, std::string_view targetBaseName)
    {
        if (aliasName.empty() || targetBaseName.empty() || aliasName == targetBaseName)
            return;
        const u32 aliasId = m_ResourceNames.Intern(aliasName);
        const u32 targetId = m_ResourceNames.Intern(targetBaseName);
        m_TextureBaseNameAliases[aliasId] = targetId;
    }

    void RenderGraph::RegisterFramebufferAlias(std::string_view aliasName, std::string_view targetBaseName)
    {
        if (aliasName.empty() || targetBaseName.empty() || aliasName == targetBaseName)
            return;
        const u32 aliasId = m_ResourceNames.Intern(aliasName);
        const u32 targetId = m_ResourceNames.Intern(targetBaseName);
        m_FramebufferBaseNameAliases[aliasId] = targetId;
    }

    std::map<std::string, std::string> RenderGraph::GetTextureBaseNameAliases() const
    {
        std::map<std::string, std::string> result;
        for (const auto& [aliasId, targetId] : m_TextureBaseNameAliases)
            result.emplace(std::string(m_ResourceNames.NameOf(aliasId)),
                           std::string(m_ResourceNames.NameOf(targetId)));
        return result;
    }

    std::map<std::string, std::string> RenderGraph::GetFramebufferBaseNameAliases() const
    {
        std::map<std::string, std::string> result;
        for (const auto& [aliasId, targetId] : m_FramebufferBaseNameAliases)
            result.emplace(std::string(m_ResourceNames.NameOf(aliasId)),
                           std::string(m_ResourceNames.NameOf(targetId)));
        return result;
    }

    FString RenderGraph::ReverseResolveTextureName(RGTextureHandle handle) const
    {
        if (!handle.IsValid())
            return {};
        EnsureResourceRegistryBuilt();
        for (const auto& info : m_RegisteredResources)
        {
            if (info.TextureHandle == handle)
                return info.Name;
        }
        return {};
    }

    FString RenderGraph::ReverseResolveFramebufferName(RGFramebufferHandle handle) const
    {
        if (!handle.IsValid())
            return {};
        EnsureResourceRegistryBuilt();
        for (const auto& info : m_RegisteredResources)
        {
            if (info.FramebufferHandle == handle)
                return info.Name;
        }
        return {};
    }

    FString RenderGraph::FindAttachmentViewParent(std::string_view name) const
    {
        if (name.empty())
            return {};
        const auto it = m_TextureViewDefinitions.find(std::string(name));
        if (it == m_TextureViewDefinitions.end())
            return {};
        // Only color-attachment views forward to a framebuffer parent.
        // Other view kinds (mip, layer, multisample resolve) parent to a
        // texture resource that has its own lifetime tracking already.
        if (it->second.Kind != TextureViewKind::FramebufferColorAttachment &&
            it->second.Kind != TextureViewKind::FramebufferDepthAttachment)
            return {};
        return it->second.ParentResource;
    }

    RenderGraph::CopyOperandDescription RenderGraph::DescribeCopyOperand(const RHI::ResourceHandle texture,
                                                                         const std::string_view passName,
                                                                         const bool asDestination) const
    {
        if (!texture.IsValid())
            return { .Name = FString("<null>") };

        const auto texelBytesOf = [this](std::string_view name) -> std::optional<u32>
        {
            RGResourceFormat format = RGResourceFormat::Unknown;
            if (const auto* info = FindRegisteredResource(name))
                format = info->Desc.Format;
            if (format == RGResourceFormat::Unknown)
            {
                if (const auto viewIt = m_TextureViewResourceDescs.find(name); viewIt != m_TextureViewResourceDescs.end())
                    format = viewIt->second.Format;
            }
            if (format == RGResourceFormat::Unknown)
                return std::nullopt;
            return RendererMemoryFormat::BytesPerTexel(ToImageFormat(format));
        };
        const auto resolvesHere = [this, texture](std::string_view name)
        {
            const auto it = m_TextureHandlesByName.find(name);
            return it != m_TextureHandlesByName.end() && ResolveTextureHandle(it->second) == texture;
        };

        // The pass's own declarations: the expanded list, so a framebuffer
        // write names each of its attachment views.
        if (const auto accessIt = m_PassAccessDeclarations.find(passName); !passName.empty() && accessIt != m_PassAccessDeclarations.end())
        {
            for (const bool wantWrite : { asDestination, !asDestination })
            {
                for (const auto& access : accessIt->second)
                {
                    if (access.IsWrite != wantWrite || !resolvesHere(access.ResourceName.ToView()))
                        continue;
                    return { .Name = access.ResourceName,
                             .DeclaredByPass = asDestination && access.IsWrite,
                             .BytesPerTexel = texelBytesOf(access.ResourceName.ToView()) };
                }
            }
        }

        for (const auto& [name, handle] : m_TextureHandlesByName)
        {
            if (ResolveTextureHandle(handle) == texture)
                return { .Name = FString(std::string_view(name)), .BytesPerTexel = texelBytesOf(name) };
        }

        for (const auto& [name, handle] : m_FramebufferHandlesByName)
        {
            // A placeholder resolves with a warning, and is never real storage.
            if (handle.Index >= static_cast<u32>(m_FramebufferHandleSlots.Num()) || m_FramebufferHandleSlots[handle.Index].IsPlaceholder)
                continue;
            const Ref<Framebuffer> framebuffer = IsFramebufferHandleCurrent(handle) ? ResolveFramebuffer(handle) : nullptr;
            if (!framebuffer)
                continue;
            u32 colorIndex = 0;
            for (const auto& attachment : framebuffer->GetSpecification().Attachments.Attachments)
            {
                const bool isDepth = attachment.TextureFormat == FramebufferTextureFormat::DEPTH24STENCIL8 ||
                                     attachment.TextureFormat == FramebufferTextureFormat::DEPTH_COMPONENT32F;
                const RHI::ResourceHandle candidate = isDepth ? framebuffer->GetDepthAttachmentHandle()
                                                              : framebuffer->GetColorAttachmentHandle(colorIndex);
                if (candidate == texture)
                {
                    return { .Name = FString(std::string(name) + (isDepth ? "[depth]" : "[" + std::to_string(colorIndex) + "]")),
                             .BytesPerTexel = RendererMemoryFormat::BytesPerTexel(attachment.TextureFormat),
                             .Samples = std::max(framebuffer->GetSpecification().Samples, 1u) };
                }
                if (!isDepth)
                    ++colorIndex;
            }
        }
        return { .Name = FString("<external>") };
    }

    RenderGraph::CopyOperandDescription RenderGraph::DescribeBlitOperand(const RHI::ResourceHandle framebuffer,
                                                                         const std::optional<u32> colorAttachment,
                                                                         const std::string_view passName,
                                                                         const bool asDestination) const
    {
        if (!framebuffer.IsValid())
            return { .Name = FString("<default framebuffer>") };

        const auto describe = [&](std::string_view name, const Ref<Framebuffer>& fb) -> CopyOperandDescription
        {
            const auto& spec = fb->GetSpecification();
            std::optional<u32> texelBytes;
            u32 colorIndex = 0;
            for (const auto& attachment : spec.Attachments.Attachments)
            {
                const bool isDepth = attachment.TextureFormat == FramebufferTextureFormat::DEPTH24STENCIL8 ||
                                     attachment.TextureFormat == FramebufferTextureFormat::DEPTH_COMPONENT32F;
                if (isDepth ? !colorAttachment : colorAttachment && *colorAttachment == colorIndex)
                    texelBytes = RendererMemoryFormat::BytesPerTexel(attachment.TextureFormat);
                if (!isDepth)
                    ++colorIndex;
            }
            bool declared = false;
            if (const auto accessIt = m_PassAccessDeclarations.find(passName); asDestination && accessIt != m_PassAccessDeclarations.end())
            {
                const FString parent(name);
                for (const auto& access : accessIt->second)
                {
                    if (!access.IsWrite)
                        continue;
                    const auto base = GetVersionLookupBaseName(access.ResourceName.ToView());
                    if (access.ResourceName == parent || base == name || FindAttachmentViewParent(access.ResourceName.ToView()) == parent ||
                        FindAttachmentViewParent(base) == parent)
                    {
                        declared = true;
                        break;
                    }
                }
            }
            return { .Name = FString(std::string(name) + (colorAttachment ? "[" + std::to_string(*colorAttachment) + "]" : "[depth]")),
                     .DeclaredByPass = declared,
                     .BytesPerTexel = texelBytes,
                     .Samples = std::max(spec.Samples, 1u) };
        };

        // Unversioned names first, so a framebuffer reads as "SceneColor" rather
        // than as whichever rename of it the map happens to list first.
        for (const bool unversionedOnly : { true, false })
        {
            for (const auto& [name, handle] : m_FramebufferHandlesByName)
            {
                if (unversionedOnly && GetVersionLookupBaseName(name) != std::string_view(name))
                    continue;
                if (handle.Index >= static_cast<u32>(m_FramebufferHandleSlots.Num()) || m_FramebufferHandleSlots[handle.Index].IsPlaceholder ||
                    !IsFramebufferHandleCurrent(handle))
                    continue;
                if (const Ref<Framebuffer> fb = ResolveFramebuffer(handle); fb && fb->GetRHIHandle() == framebuffer)
                    return describe(name, fb);
            }
        }
        return { .Name = FString(colorAttachment ? "<external>[" + std::to_string(*colorAttachment) + "]" : "<external>[depth]") };
    }

    const TArray64<RGAccessDeclaration>* RenderGraph::GetDeclaredPassAccesses(const std::string_view passName) const
    {
        const auto it = m_PassAccessDeclarations.find(passName);
        return it == m_PassAccessDeclarations.end() ? nullptr : &it->second;
    }

    auto RenderGraph::GetLastWriterPassName(std::string_view resourceName) const -> const FString&
    {
        static const FString emptyName;
        if (resourceName.empty())
            return emptyName;
        if (const auto it = m_LastWriterPassNameByResource.find(resourceName);
            it != m_LastWriterPassNameByResource.end())
        {
            return it->second;
        }
        return emptyName;
    }

    bool RenderGraph::IsTextureHandleCurrent(RGTextureHandle handle) const
    {
        EnsureResourceRegistryBuilt();

        if (!handle.IsValid() || handle.Index >= static_cast<sizet>(m_TextureHandleSlots.Num()))
            return false;

        const auto& slot = m_TextureHandleSlots[handle.Index];
        return slot.Alive && slot.Generation == handle.Generation;
    }

    bool RenderGraph::IsBufferHandleCurrent(RGBufferHandle handle) const
    {
        EnsureResourceRegistryBuilt();

        if (!handle.IsValid() || handle.Index >= static_cast<sizet>(m_BufferHandleSlots.Num()))
            return false;

        const auto& slot = m_BufferHandleSlots[handle.Index];
        return slot.Alive && slot.Generation == handle.Generation;
    }

    bool RenderGraph::IsFramebufferHandleCurrent(RGFramebufferHandle handle) const
    {
        EnsureResourceRegistryBuilt();

        if (!handle.IsValid() || handle.Index >= static_cast<sizet>(m_FramebufferHandleSlots.Num()))
            return false;

        const auto& slot = m_FramebufferHandleSlots[handle.Index];
        return slot.Alive && slot.Generation == handle.Generation;
    }

    void RenderGraph::ConnectPass(const std::string& outputPass, const std::string& inputPass)
    {
        OLO_PROFILE_FUNCTION();

        if (!ContainsGraphEntry(outputPass))
        {
            OLO_CORE_ERROR("RenderGraph::ConnectPass: Output pass '{}' not found!", outputPass);
            return;
        }

        if (!ContainsGraphEntry(inputPass))
        {
            OLO_CORE_ERROR("RenderGraph::ConnectPass: Input pass '{}' not found!", inputPass);
            return;
        }

        if (Levers::RenderGraphDiagnostics())
            OLO_CORE_TRACE("Connecting passes (ordering only): {} -> {}", outputPass, inputPass);
        AddExecutionDependency(outputPass, inputPass);
    }

    void RenderGraph::AddExecutionDependency(const std::string& beforePass, const std::string& afterPass, bool persistent)
    {
        OLO_PROFILE_FUNCTION();

        if (!ContainsGraphEntry(beforePass))
        {
            OLO_CORE_ERROR("RenderGraph::AddExecutionDependency: Pass '{}' not found!", beforePass);
            return;
        }

        if (!ContainsGraphEntry(afterPass))
        {
            OLO_CORE_ERROR("RenderGraph::AddExecutionDependency: Pass '{}' not found!", afterPass);
            return;
        }

        if (Levers::RenderGraphDiagnostics())
            OLO_CORE_TRACE("Adding execution dependency (ordering only): {} -> {}", beforePass, afterPass);

        // Only add dependency for execution ordering, no framebuffer piping (avoid duplicates)
        if (auto& deps = m_Dependencies[afterPass]; std::ranges::find(deps, beforePass) == deps.end())
        {
            deps.Add(beforePass);
        }

        if (persistent)
        {
            auto& explicitDeps = m_ExplicitDependencies[afterPass];
            if (std::ranges::find(explicitDeps, beforePass) == explicitDeps.end())
            {
                explicitDeps.Add(beforePass);
            }
        }

        m_DependencyGraphDirty = true;
    }

    void RenderGraph::AddPostPassHook(const std::string_view key, PostPassHook hook)
    {
        if (key.empty() || !hook)
            return;
        for (auto& [existingKey, existingHook] : m_PostPassHooks)
        {
            if (existingKey.ToView() == key)
            {
                existingHook = std::move(hook);
                return;
            }
        }
        m_PostPassHooks.AddTail({ FString(key), std::move(hook) });
    }

    void RenderGraph::RemovePostPassHook(const std::string_view key)
    {
        for (auto* node = m_PostPassHooks.GetHead(); node;)
        {
            auto* next = node->GetNextNode();
            if (node->GetValue().first.ToView() == key)
                m_PostPassHooks.RemoveNode(node);
            node = next;
        }
    }

    void RenderGraph::Execute()
    {
        OLO_PROFILE_FUNCTION();
        OLO_PERF_SCOPE_AUTO("RG::Execute");

        // What this graph's passes draw (#1669), for whoever built the graph
        // without a renderer around it; a renderer has published already.
        PublishDeclaredDraws();

        m_LastExecutionTimings.Reset();
        m_LastExecutionTimings.Reserve(m_ExecutionOrder.Num());
        m_ResolveFailures.Reset();
        // Last frame's epilogue objects belong to the pool now; a frame that
        // aborts below must not hand them to the epilogue again (#1331).
        m_FrameEpilogueFramebuffers.clear();
        m_FrameEpilogueTextures.clear();

        for (auto& slot : m_TextureHandleSlots)
            slot.PlaceholderWarnedThisFrame = false;
        for (auto& slot : m_FramebufferHandleSlots)
            slot.PlaceholderWarnedThisFrame = false;
        for (auto& slot : m_BufferHandleSlots)
            slot.PlaceholderWarnedThisFrame = false;

        const bool sequentialSubmissionPlan = Levers::RenderGraphSequential();
        if (m_DependencyGraphDirty)
        {
            if (!UpdateDependencyGraph())
            {
                // Cycle detected — m_ExecutionOrder is empty. Abort execution;
                // running with a partial topo order would execute the wrong
                // subset of passes in the wrong order. Keep the dirty flag
                // set so a corrected graph can retry.
                OLO_CORE_ERROR("RenderGraph::Execute: aborting because dependency graph rebuild failed");
                // The graph is over for this frame: what follows is epilogue.
                m_OutOfBandLedger.BeginEpilogue();
                m_TransientPool.ReleaseAll();
                m_TransientPool.Trim(m_TransientPoolMaxBucketSize);
                return;
            }
            ResolveFinalPass();
            m_DependencyGraphDirty = false;

            // Compute backward reachability from the final output.
            // This determines which passes are needed for the final output.
            ComputeReachability();
            ComputeBarrierPlan();
            RebuildTransientPlan();

            // Cache the submission plan after barrier planning so
            // the execution loop below is a simple sequential walk over a pre-built
            // IR rather than repeating inline barrier-map lookups every frame.
            m_CachedSubmissionPlan = BuildSubmissionPlan(sequentialSubmissionPlan);
            m_CachedSubmissionPlanSequential = sequentialSubmissionPlan;
            LogSubmissionPlanIfChanged();
        }
        else if (m_CachedSubmissionPlanSequential != sequentialSubmissionPlan)
        {
            // This is a scheduling-only A/B: dependency, transient and normal
            // barrier plans remain valid, while FenceWait/FenceSignal commands
            // are added or removed for the next frame.
            m_CachedSubmissionPlan = BuildSubmissionPlan(sequentialSubmissionPlan);
            m_CachedSubmissionPlanSequential = sequentialSubmissionPlan;
            LogSubmissionPlanIfChanged();
        }

        // A clear requested from outside Execute (RequestTransientPoolClear)
        // happens here, before this frame acquires anything and after this
        // frame's reclaim generation advanced -- the only point where the Vulkan
        // deferred reclaim's two-generation wait covers every frame that can
        // still name a pooled object, including this frame's UI sampling the
        // previous frame's output (see RequestTransientPoolClear).
        if (m_TransientPoolClearRequested)
        {
            m_TransientPool.Clear();
            m_TransientPoolClearRequested = false;
        }

        MaterializeTransientResources();
        RenderTargetCopyLedger::BeginGraphFrame(*this);

        // Run the pre-built submission-plan IR through the extracted plan
        // executor module. The executor is a thin loop
        // over the cached IR that dispatches each command to the abstract
        // RGCommandContext — backend bindings stay one level deeper in
        // OpenGLRendererAPI.
        RGCommandContext commandContext;
        commandContext.SetRenderGraph(this);
        // Compose the keyed post-pass listeners (issue #607) into the single
        // callable the plan executor expects. Empty when no listener is
        // registered, so the executor's per-pass hook check stays a cheap
        // bool test in the common case.
        PostPassHook composedPostPassHook;
        const bool blackSquareHunt = IsBlackSquareHuntEnabled();
        if (m_PostPassHooks.Num() != 0 || blackSquareHunt)
        {
            composedPostPassHook = [this, blackSquareHunt](std::string_view passName, RenderGraph& graph)
            {
                for (const auto& [key, hook] : m_PostPassHooks)
                {
                    if (hook)
                        hook(passName, graph);
                }
                if (blackSquareHunt)
                {
                    if (const auto nodeIt = m_NodeLookup.find(passName); nodeIt != m_NodeLookup.end() && nodeIt->second)
                        HuntBlackSquares(passName, nodeIt->second->GetTarget());
                    // Watchlist: re-scan the known victims at EVERY hook (hooks
                    // fire for no-op passes too) so the log pinpoints the pass
                    // interval where a victim's content turns corrupt.
                    static constexpr std::pair<const char*, const char*> kWatch[] = {
                        { "SceneColor", "watch[SceneColor] " },
                        { "AOApplyColor", "watch[AOApplyColor] " },
                        { "BloomColor", "watch[BloomColor] " },
                    };
                    for (const auto& [watchName, watchTag] : kWatch)
                    {
                        if (const auto fbHandle = graph.GetFramebufferHandle(watchName); fbHandle.IsValid())
                        {
                            if (auto fb = graph.ResolveFramebuffer(fbHandle))
                                HuntBlackSquares(passName, fb, watchTag);
                        }
                    }
                }
            };
        }
        // Bind the descriptor heap before any pass runs, and publish whatever is
        // already dirty.
        //
        // THIS IS NOT SUFFICIENT ON ITS OWN, and an earlier version of this
        // comment claimed it was ("every transient view this frame was minted
        // during planning"). That is false: a pass mints its views inside its own
        // Execute, below, so this frame's transient descriptors do not exist yet.
        // `RGCommandContext::FlushHeapOffsets` re-publishes at each converted
        // pass, which is what actually gets them to the GPU. This call still
        // earns its place — it establishes the heap's SSBO binding for the frame,
        // which a pass that only reads persistent views would otherwise never do.
        RHI::DescriptorHeap::Get().Flush();

        // Out-of-band ledger (#1331): accesses from here to the end of the
        // plan belong to the pass the executor names; a no-op when no frame
        // is open on this graph's ledger.
        m_OutOfBandLedger.BeginGraph();

        m_LastExecutionTimings = RenderGraphPlanExecutor::ExecutePlan({
            .SubmissionPlan = std::span<const SubmissionCommand>(m_CachedSubmissionPlan.GetData(), static_cast<sizet>(m_CachedSubmissionPlan.Num())),
            .Context = commandContext,
            .RuntimeBarrierExecutionEnabled = m_RuntimeBarrierExecutionEnabled,
            .IsPassReachable = [this](std::string_view passName)
            { return IsPassReachable(passName); },
            .BatchEventHook = m_BatchEventHook,
            .PostPassHook = composedPostPassHook,
            .GraphForPostPassHook = this,
            .PassEntryPublication = m_PassEntryPublication,
            .GraphForBarrierResolution = this,
            .OutOfBandLedger = &m_OutOfBandLedger,
        });
        commandContext.SetRenderGraph(nullptr);

        // Third pass: fire extraction callbacks queued by passes during Execute().
        FlushExtractions();

        // Resolve every declared frame-epilogue read while its backing still
        // belongs to this frame: after ReleaseAll a pooled object is the pool's.
        for (const FrameEpilogueRead& read : m_FrameEpilogueReads)
        {
            const std::string_view name = read.Resource.ToView();
            if (const auto framebufferHandle = GetFramebufferHandle(name); framebufferHandle.IsValid())
            {
                if (Ref<Framebuffer> framebuffer = ResolveFramebuffer(framebufferHandle))
                    m_FrameEpilogueFramebuffers[std::string(name)] = std::move(framebuffer);
            }
            else if (const auto textureHandle = GetTextureHandle(name); textureHandle.IsValid())
            {
                if (const RHI::ResourceHandle texture = ResolveTextureHandle(textureHandle); texture.IsValid())
                    m_FrameEpilogueTextures[std::string(name)] = texture;
            }
        }
        m_OutOfBandLedger.BeginEpilogue();
        // Named while this frame's physical resources are still its own.
        RenderTargetCopyLedger::EndGraphFrame(*this);

        // Before the pool takes this frame's objects back: every pass reference to a pooled
        // framebuffer this frame did not acquire is stale, and dropping it is what lets the
        // Trim below actually free what it evicts (#1342). The frame-epilogue references
        // above are the graph's own and are released by the next Execute.
        const auto isStale = [this](const Framebuffer* framebuffer)
        { return m_TransientPool.IsStalePooledFramebuffer(framebuffer); };
        for (auto& [name, node] : m_NodeLookup)
        {
            if (node)
                node->ReleaseStaleFramebuffers(isStale);
        }
        ReleaseDepartedNodeFramebuffers(isStale);
        // The graph's own handle slots too: materialization overwrites only the slots it
        // allocates, so a slot whose handle this topology no longer materializes would keep
        // the last object it was given.
        for (auto& physical : m_PhysicalFramebuffers)
        {
            if (physical.FB && isStale(physical.FB.Raw()))
                physical.FB.Reset();
        }

        m_TransientPool.ReleaseAll();
        m_TransientPool.Trim(m_TransientPoolMaxBucketSize);

        // The descriptor heap's frame-transient ring resets at exactly this
        // moment and for exactly this reason (issue #691, ADR 0011
        // §1.2): `ReleaseAll` is when the physical objects the transient
        // descriptors named stop being owned by the passes that used them.
        // Retiring the views here bumps their generations, so a transient
        // HeapOffset held into the next frame is DETECTABLY stale rather than
        // silently pointing at the next tenant of that ring slot.
        RHI::DescriptorHeap::Get().ResetFrameTransients();
    }

    void RenderGraph::RecordResolveFailure(const std::string_view passName, const std::string_view reason) const
    {
        if (passName.empty() || reason.empty())
            return;

        auto existing = std::ranges::find_if(m_ResolveFailures,
                                             [passName, reason](const ResolveFailure& failure)
                                             {
                                                 return failure.PassName.ToView() == passName &&
                                                        failure.Reason.ToView() == reason;
                                             });

        if (existing != m_ResolveFailures.end())
        {
            ++existing->Count;
            return;
        }

        m_ResolveFailures.Add(ResolveFailure{
            .PassName = std::string(passName),
            .Reason = std::string(reason),
            .Count = 1,
        });
    }

    ImageFormat RenderGraph::ToImageFormat(const RGResourceFormat format)
    {
        switch (format)
        {
            case RGResourceFormat::R8UNorm:
                return ImageFormat::R8;
            case RGResourceFormat::R32Float:
                return ImageFormat::R32F;
            case RGResourceFormat::R32Int:
                return ImageFormat::R32I;
            case RGResourceFormat::RG16Float:
                return ImageFormat::RG16F;
            case RGResourceFormat::RGBA8UNorm:
                return ImageFormat::RGBA8;
            case RGResourceFormat::RGBA16Float:
                return ImageFormat::RGBA16F;
            case RGResourceFormat::RGBA32Float:
                return ImageFormat::RGBA32F;
            case RGResourceFormat::Depth24Stencil8:
                return ImageFormat::DEPTH24STENCIL8;
            case RGResourceFormat::Depth32Float:
                return ImageFormat::R32F;
            case RGResourceFormat::Unknown:
            default:
                return ImageFormat::None;
        }
    }

    FramebufferTextureFormat RenderGraph::ToFramebufferFormat(const RGResourceFormat format)
    {
        switch (format)
        {
            case RGResourceFormat::RGBA8UNorm:
                return FramebufferTextureFormat::RGBA8;
            case RGResourceFormat::RGBA16Float:
                return FramebufferTextureFormat::RGBA16F;
            case RGResourceFormat::RG16Float:
                return FramebufferTextureFormat::RG16F;
            case RGResourceFormat::RGBA32Float:
                return FramebufferTextureFormat::RGBA32F;
            case RGResourceFormat::Depth24Stencil8:
                return FramebufferTextureFormat::DEPTH24STENCIL8;
            case RGResourceFormat::Depth32Float:
                return FramebufferTextureFormat::DEPTH_COMPONENT32F;
            case RGResourceFormat::R32Int:
                return FramebufferTextureFormat::RED_INTEGER;
            case RGResourceFormat::R32Float:
                return FramebufferTextureFormat::R32F;
            case RGResourceFormat::R8UNorm:
            case RGResourceFormat::Unknown:
            default:
                return FramebufferTextureFormat::None;
        }
    }

    void RenderGraph::MaterializeTransientResources()
    {
        OLO_PROFILE_FUNCTION();

        if (!m_RuntimeTransientMaterializationEnabled)
            return;

        if (m_TransientPlan.IsEmpty())
            return;

        if (RendererAPI::GetAPI() == RendererAPI::API::None)
            return;

        // Per (alias-group + alias-slot) — used during pass 1 to acquire a
        // GPU object once and reuse it for every WillAllocate=true entry that
        // shares the same group+slot. The transient planner already proved
        // these entries have non-overlapping lifetimes, so a single physical
        // resource backs them all.
        RGTransparentStringMap<Ref<Texture>> textureAliasesBySlot;
        RGTransparentStringMap<Ref<Framebuffer>> framebufferAliasesBySlot;
        RGTransparentStringMap<Ref<StorageBuffer>> bufferAliasesBySlot;

        // Per alias-group only (any slot) — used during pass 2 to wire a
        // WillAllocate=false handle to *some* live sibling in the same group.
        // These handles previously got their physical pointer nulled even
        // when a sibling alias still held the live GPU object, breaking the
        // invariant that "the GPU object is shared by everyone in the group."
        // External consumers querying these handles (editor picking, frame
        // capture thumbnails) saw null where the actual resource was sitting
        // one alias-step away.
        RGTransparentStringMap<Ref<Texture>> textureAliasesByGroup;
        RGTransparentStringMap<Ref<Framebuffer>> framebufferAliasesByGroup;
        RGTransparentStringMap<Ref<StorageBuffer>> bufferAliasesByGroup;

        textureAliasesBySlot.reserve(m_TransientPlan.Num());
        framebufferAliasesBySlot.reserve(m_TransientPlan.Num());
        bufferAliasesBySlot.reserve(m_TransientPlan.Num());
        textureAliasesByGroup.reserve(m_TransientPlan.Num());
        framebufferAliasesByGroup.reserve(m_TransientPlan.Num());
        bufferAliasesByGroup.reserve(m_TransientPlan.Num());

        const auto entryIsManaged = [this](const RenderGraph::TransientPlanEntry& entry) -> bool
        {
            // Skip resources whose physical backing is owned outside the
            // transient pool — imported resources keep the importer's slot,
            // externally-backed transients resolve to caller-supplied backing,
            // and WriteNewVersion renames resolve to their source's physical.
            // Either case must preserve the existing physical pointer (and a
            // version alias must never receive its own pool object — the
            // planner already marks them skip, this is the defensive belt).
            return !m_ImportedResources.contains(entry.Resource) &&
                   !IsExternallyBackedTransientResource(entry.Resource.ToView()) &&
                   !m_VersionAliasTargets.contains(entry.Resource);
        };

        const bool poisonTransients = IsTransientPoisonEnabled();
        const bool disableAliasing = IsTransientAliasingDisabled();
        if (poisonTransients || disableAliasing)
        {
            static bool s_LoggedTransientDebugMode = false;
            if (!s_LoggedTransientDebugMode)
            {
                s_LoggedTransientDebugMode = true;
                OLO_CORE_WARN("RenderGraph transient debug mode: poison={}, aliasing disabled={}",
                              poisonTransients, disableAliasing);
            }
        }

        // -------------------------------------------------------------------
        // Pass 1: acquire GPU objects for WillAllocate=true entries and wire
        // each entry's handle to its slot's physical pointer. Populate the
        // by-group map alongside so pass 2 can find sibling aliases.
        // -------------------------------------------------------------------
        for (const auto& entry : m_TransientPlan)
        {
            if (!entryIsManaged(entry))
                continue;

            const auto descriptorIt = m_TransientResourceDescs.find(entry.Resource);
            if (descriptorIt == m_TransientResourceDescs.end())
                continue;

            const auto& desc = descriptorIt->second;

            if (!entry.WillAllocate)
            {
                if (!disableAliasing)
                    continue; // pass 2 — inherits a sibling's physical

                // OLO_RG_DISABLE_ALIASING must bypass alias SHARING only, not the
                // planner's descriptor validation. WillAllocate=false covers both
                // "shares a slot with a sibling" (which should allocate its own
                // object here) and "the descriptor was rejected outright" —
                // missing dimensions, unknown/unsupported format, zero-size
                // buffer. Letting the latter through turns a clean planner skip
                // into a failed GL allocation that only reproduces under the
                // debug flag, which is precisely when you are trying to isolate
                // something else.
                if (!IsTransientDescriptorAllocatable(desc))
                    continue;
            }

            // With aliasing disabled every resource keys the acquire map by its
            // own name, so no two live resources can share a physical object.
            const auto aliasKey = disableAliasing
                                      ? entry.Resource
                                      : entry.AliasGroup + "#" + std::to_string(entry.AliasSlot);

            switch (desc.Kind)
            {
                case RGResourceHandle::Kind::Texture2D:
                case RGResourceHandle::Kind::Texture2DArray:
                case RGResourceHandle::Kind::TextureCube:
                case RGResourceHandle::Kind::TextureCubeArray:
                {
                    auto textureIt = textureAliasesBySlot.find(aliasKey.ToView());
                    if (textureIt == textureAliasesBySlot.end())
                    {
                        TextureSpecification spec;
                        spec.Width = desc.Width;
                        spec.Height = desc.Height;
                        spec.Format = ToImageFormat(desc.Format);
                        spec.GenerateMips = desc.MipLevels > 1;
                        spec.MipLevels = desc.MipLevels;
                        spec.Samples = std::max(desc.Samples, 1u);

                        auto transientTexture = m_TransientPool.AcquireTexture(spec);
                        if (poisonTransients)
                            PoisonTexture(transientTexture, spec, PoisonColorForResource(entry.Resource.ToView()));
                        textureIt = textureAliasesBySlot.emplace(aliasKey, transientTexture).first;
                        // First time we've seen this alias group with a live
                        // physical — record it so pass 2's siblings can share.
                        textureAliasesByGroup.try_emplace(entry.AliasGroup.ToStdString(), transientTexture);
                    }

                    if (const auto texHandleIt = m_TextureHandlesByName.find(entry.Resource);
                        texHandleIt != m_TextureHandlesByName.end() &&
                        texHandleIt->second.Index < static_cast<sizet>(m_PhysicalTextures.Num()))
                    {
                        // BOTH currencies, read off the one pooled Ref in one
                        // statement (issue #691). See
                        // PhysicalTexture: the "exactly one is set" rule covers
                        // IMPORTS, where the importer only ever has one. The
                        // planner holds the object, so it has both and they
                        // cannot describe different textures.
                        //
                        // Setting Handle is what lets a consumer copy to/from a
                        // transient in the identity currency — without it,
                        // ResolveTextureHandle answers null for every transient
                        // and any pass whose other operand migrated is stuck.
                        auto& phys = m_PhysicalTextures[texHandleIt->second.Index];
                        const auto& pooled = textureIt->second;
                        phys.TextureID = pooled ? pooled->GetRendererID() : 0u;
                        phys.Handle = pooled ? pooled->GetRHIHandle() : RHI::NullResource;
                    }
                    break;
                }
                case RGResourceHandle::Kind::Framebuffer:
                {
                    auto framebufferIt = framebufferAliasesBySlot.find(aliasKey.ToView());
                    if (framebufferIt == framebufferAliasesBySlot.end())
                    {
                        // The one descriptor -> specification conversion, shared
                        // with DescribeFramebuffer so a pass's declared draw
                        // targets (#1669) are the targets allocated here.
                        const FramebufferSpecification spec = BuildFramebufferSpecification(desc, entry.Resource.ToView());

                        auto transientFramebuffer = m_TransientPool.AcquireFramebuffer(spec);
                        if (poisonTransients)
                            PoisonFramebuffer(transientFramebuffer, PoisonColorForResource(entry.Resource.ToView()));
                        framebufferIt = framebufferAliasesBySlot.emplace(aliasKey, transientFramebuffer).first;
                        framebufferAliasesByGroup.try_emplace(entry.AliasGroup.ToStdString(), transientFramebuffer);
                    }

                    if (const auto fbHandleIt = m_FramebufferHandlesByName.find(entry.Resource);
                        fbHandleIt != m_FramebufferHandlesByName.end() &&
                        fbHandleIt->second.Index < static_cast<sizet>(m_PhysicalFramebuffers.Num()))
                    {
                        m_PhysicalFramebuffers[fbHandleIt->second.Index].FB = framebufferIt->second;
                    }
                    break;
                }
                case RGResourceHandle::Kind::UniformBuffer:
                case RGResourceHandle::Kind::StorageBuffer:
                {
                    auto bufferIt = bufferAliasesBySlot.find(aliasKey);
                    if (bufferIt == bufferAliasesBySlot.end())
                    {
                        auto transientBuffer = m_TransientPool.AcquireBuffer(desc.Width);
                        if (poisonTransients)
                        {
                            [[maybe_unused]] const auto& loggedColor = PoisonColorForResource(entry.Resource.ToView());
                            PoisonBuffer(transientBuffer);
                        }
                        bufferIt = bufferAliasesBySlot.emplace(aliasKey, transientBuffer).first;
                        bufferAliasesByGroup.try_emplace(entry.AliasGroup.ToStdString(), transientBuffer);
                    }

                    if (const auto bufferHandleIt = m_BufferHandlesByName.find(entry.Resource);
                        bufferHandleIt != m_BufferHandlesByName.end() &&
                        bufferHandleIt->second.Index < static_cast<sizet>(m_PhysicalBuffers.Num()))
                    {
                        // The graph holds the pooled Ref itself, so it sets BOTH
                        // currencies off one pointer — the PhysicalTexture
                        // executor contract, extended to buffers.
                        m_PhysicalBuffers[bufferHandleIt->second.Index].BufferID = bufferIt->second ? bufferIt->second->GetRendererID() : 0;
                        m_PhysicalBuffers[bufferHandleIt->second.Index].Handle = bufferIt->second ? bufferIt->second->GetRHIHandle() : RHI::ResourceHandle{};
                    }
                    break;
                }
                case RGResourceHandle::Kind::Unknown:
                default:
                    break;
            }
        }

        // -------------------------------------------------------------------
        // Pass 2: WillAllocate=false entries inherit the physical resource of
        // any sibling in the same alias group. If no sibling exists (i.e. the
        // entire group is unallocated this frame), the handle's physical is
        // explicitly cleared so a stale pointer from a previous frame can't
        // resolve to a now-recycled GPU object.
        // -------------------------------------------------------------------
        if (disableAliasing)
            return; // every managed entry already acquired its own physical in pass 1

        for (const auto& entry : m_TransientPlan)
        {
            if (!entryIsManaged(entry))
                continue;

            const auto descriptorIt = m_TransientResourceDescs.find(entry.Resource);
            if (descriptorIt == m_TransientResourceDescs.end())
                continue;

            if (entry.WillAllocate)
                continue; // already handled in pass 1

            const auto& desc = descriptorIt->second;

            switch (desc.Kind)
            {
                case RGResourceHandle::Kind::Texture2D:
                case RGResourceHandle::Kind::Texture2DArray:
                case RGResourceHandle::Kind::TextureCube:
                case RGResourceHandle::Kind::TextureCubeArray:
                {
                    Ref<Texture> sibling;
                    if (const auto it = textureAliasesByGroup.find(entry.AliasGroup); it != textureAliasesByGroup.end())
                        sibling = it->second;

                    if (const auto texHandleIt = m_TextureHandlesByName.find(entry.Resource);
                        texHandleIt != m_TextureHandlesByName.end() &&
                        texHandleIt->second.Index < static_cast<sizet>(m_PhysicalTextures.Num()))
                    {
                        // BOTH currencies, like pass 1's acquire. Setting only
                        // the native id here would leave every ALIASED (unallocated,
                        // sibling-inheriting) resource resolving to a null identity,
                        // so a pass reading it through ResolveTextureHandle would
                        // bind nothing — silently, and only for the aliased half of
                        // the plan.
                        auto& phys = m_PhysicalTextures[texHandleIt->second.Index];
                        phys.TextureID = sibling ? sibling->GetRendererID() : 0;
                        phys.Handle = sibling ? sibling->GetRHIHandle() : RHI::NullResource;
                    }
                    break;
                }
                case RGResourceHandle::Kind::Framebuffer:
                {
                    Ref<Framebuffer> sibling;
                    if (const auto it = framebufferAliasesByGroup.find(entry.AliasGroup); it != framebufferAliasesByGroup.end())
                        sibling = it->second;

                    if (const auto fbHandleIt = m_FramebufferHandlesByName.find(entry.Resource);
                        fbHandleIt != m_FramebufferHandlesByName.end() &&
                        fbHandleIt->second.Index < static_cast<sizet>(m_PhysicalFramebuffers.Num()))
                    {
                        m_PhysicalFramebuffers[fbHandleIt->second.Index].FB = sibling;
                    }
                    break;
                }
                case RGResourceHandle::Kind::UniformBuffer:
                case RGResourceHandle::Kind::StorageBuffer:
                {
                    Ref<StorageBuffer> sibling;
                    if (const auto it = bufferAliasesByGroup.find(entry.AliasGroup); it != bufferAliasesByGroup.end())
                        sibling = it->second;

                    if (const auto bufferHandleIt = m_BufferHandlesByName.find(entry.Resource);
                        bufferHandleIt != m_BufferHandlesByName.end() &&
                        bufferHandleIt->second.Index < static_cast<sizet>(m_PhysicalBuffers.Num()))
                    {
                        // Alias fan-out sets BOTH currencies too — item 4 of
                        // the boundary doc found exactly this site-class
                        // setting only the native id (silent null identity on
                        // the aliased half of a plan).
                        m_PhysicalBuffers[bufferHandleIt->second.Index].BufferID = sibling ? sibling->GetRendererID() : 0;
                        m_PhysicalBuffers[bufferHandleIt->second.Index].Handle = sibling ? sibling->GetRHIHandle() : RHI::ResourceHandle{};
                    }
                    break;
                }
                case RGResourceHandle::Kind::Unknown:
                default:
                    break;
            }
        }
    }

    void RenderGraph::Resize(u32 width, u32 height)
    {
        OLO_PROFILE_FUNCTION();
        const bool dimensionsChanged = (width != m_PhysicalWidth) || (height != m_PhysicalHeight);
        if (dimensionsChanged)
            m_TemporalHistoryRegistry.Invalidate(TemporalHistoryInvalidationCause::ViewportResized);
        m_PhysicalWidth = width;
        m_PhysicalHeight = height;

        // Resize every node's framebuffer, tracking whether ANY node actually
        // changed size. A node can change size here even when the display
        // (physical) dimensions did not: a prior FSR1 scene-band render
        // (Upscale != Off shrinks the ScenePass / AO targets below display res —
        // see RenderPipeline::PopulateBlackboard) leaves those nodes reduced, and
        // this loop restores them to full display res. That must still evict the
        // pool (below), or its stale reduced-size transients leak into the next
        // frames — see the Clear() comment.
        bool anyNodeResized = false;
        for (auto& [name, node] : m_NodeLookup)
        {
            const auto& beforeSpec = node->GetFramebufferSpecification();
            const u32 beforeW = beforeSpec.Width;
            const u32 beforeH = beforeSpec.Height;
            node->ResizeFramebuffer(width, height);
            const auto& afterSpec = node->GetFramebufferSpecification();
            if (afterSpec.Width != beforeW || afterSpec.Height != beforeH)
                anyNodeResized = true;
        }

        // Evict cached transient framebuffers / textures whose dimensions are
        // now stale. The pool keys by full spec (incl. width/height), so on a
        // viewport resize the post-resize Acquire calls all miss into fresh
        // buckets and the old buckets sit around forever — both leaking GPU
        // memory (each orphaned FB carries its color+depth attachments) AND
        // letting the alias-group resolver hand a stale-size sibling to a
        // downstream pass, which then blits old-size content into the new-size
        // target and produces visible "duplicated, offset" ghost geometry.
        //
        // Clear() also wipes any acquired-but-not-yet-released items. That is
        // safe here because Resize() runs in OnUpdate before the frame's
        // rendering begins; the previous frame's ReleaseAll has already
        // returned everything to the pool.
        //
        // We clear when the display dims changed OR any node's framebuffer
        // actually resized — NOT only on a display-dimension change. The latter
        // misses the case where the display size is unchanged but a node was
        // restored from a reduced FSR1 scene band to full res (a forward
        // Upscale-off transition inside one process), which leaves the pool
        // holding stale reduced-size (and paired stale full-size) transients
        // whose alias groups get handed to a downstream pass for the first
        // frames after the transition — the order-dependent black-scene-for-
        // ~2-frames regression of issue #563. A genuinely idle resize (the
        // editor re-emitting the same viewport size with no node actually
        // changing size) still skips the Clear, so steady-state frames don't
        // churn the pool.
        if (dimensionsChanged || anyNodeResized)
        {
            NotifyNodeFramebufferResized();
        }

        // Physical resize resets render viewport overrides on all FBOs.
        // Re-apply the current DRS scale so the render viewport is correct
        // for the new physical dimensions (scale 1.0 means no-op).
        if (GetEffectiveRenderScale() < 1.0f)
        {
            const auto renderW = static_cast<u32>(glm::floor(static_cast<f32>(m_PhysicalWidth) * GetEffectiveRenderScale()));
            const auto renderH = static_cast<u32>(glm::floor(static_cast<f32>(m_PhysicalHeight) * GetEffectiveRenderScale()));
            for (auto& [name, node] : m_NodeLookup)
            {
                node->ApplyRenderViewport(renderW, renderH);
            }
        }
    }

    void RenderGraph::SetRenderScale(const f32 scale)
    {
        OLO_PROFILE_FUNCTION();
        const u32 previousRenderWidth = GetRenderWidth();
        const u32 previousRenderHeight = GetRenderHeight();
        m_RenderScale = glm::clamp(scale, 0.25f, 1.0f);

        if (m_PhysicalWidth == 0 || m_PhysicalHeight == 0)
            return;

        const auto renderW = static_cast<u32>(glm::floor(static_cast<f32>(m_PhysicalWidth) * GetEffectiveRenderScale()));
        const auto renderH = static_cast<u32>(glm::floor(static_cast<f32>(m_PhysicalHeight) * GetEffectiveRenderScale()));

        if (renderW != previousRenderWidth || renderH != previousRenderHeight)
            m_TemporalHistoryRegistry.Invalidate(TemporalHistoryInvalidationCause::DynamicResolutionChanged);

        for (auto& [name, node] : m_NodeLookup)
        {
            if (GetEffectiveRenderScale() >= 1.0f)
            {
                node->ApplyRenderViewport(0u, 0u);
            }
            else
            {
                node->ApplyRenderViewport(renderW, renderH);
            }
        }
    }

    u32 RenderGraph::GetRenderWidth() const
    {
        if (m_PhysicalWidth == 0)
            return 0u;
        return static_cast<u32>(glm::floor(static_cast<f32>(m_PhysicalWidth) * GetEffectiveRenderScale()));
    }

    u32 RenderGraph::GetRenderHeight() const
    {
        if (m_PhysicalHeight == 0)
            return 0u;
        return static_cast<u32>(glm::floor(static_cast<f32>(m_PhysicalHeight) * GetEffectiveRenderScale()));
    }

    void RenderGraph::SetRenderScaleHeld(const bool held)
    {
        if (held == m_RenderScaleHeld)
            return;
        m_RenderScaleHeld = held;
        if (held && m_RenderScale < 1.0f)
        {
            OLO_CORE_WARN("RenderGraph: an upscale preset owns the internal scale; the dynamic render scale {} is held "
                          "at 1.0 until the preset is Off",
                          m_RenderScale);
        }
        // A held sub-1 scale changes the rendered size either way. SetRenderScale
        // measures its "previous" size after the flag flipped, so the
        // invalidation is raised here; it then re-applies the viewports.
        if (m_RenderScale < 1.0f && m_PhysicalWidth != 0u && m_PhysicalHeight != 0u)
            m_TemporalHistoryRegistry.Invalidate(TemporalHistoryInvalidationCause::DynamicResolutionChanged);
        SetRenderScale(m_RenderScale);
    }

    glm::vec2 RenderGraph::GetRenderScaleBounds() const
    {
        if (m_PhysicalWidth == 0 || m_PhysicalHeight == 0)
            return { 1.0f, 1.0f };
        const auto rw = static_cast<f32>(GetRenderWidth());
        const auto rh = static_cast<f32>(GetRenderHeight());
        return { rw / static_cast<f32>(m_PhysicalWidth), rh / static_cast<f32>(m_PhysicalHeight) };
    }

    void RenderGraph::SetFinalPass(const std::string& passName)
    {
        m_FinalPassName = passName;
        m_HasExplicitFinalPass = true;
        m_DependencyGraphDirty = true;
    }

    bool RenderGraph::IsFinalPass(std::string_view passName) const
    {
        return passName == m_FinalPassName;
    }

    TArray64<RenderGraph::ConnectionInfo> RenderGraph::GetConnections() const
    {
        TArray64<ConnectionInfo> result;
        for (const auto& [input, outputs] : m_Dependencies)
        {
            for (const auto& output : outputs)
            {
                result.Add({ output, input, 0 });
            }
        }
        return result;
    }

    TArray64<RenderGraph::NodeSubmissionInfo> RenderGraph::GetNodeSubmissionInfo() const
    {
        TArray64<NodeSubmissionInfo> result;
        result.Reserve(m_NodeLookup.size());

        const auto appendEntryInfo = [this, &result](std::string_view name)
        {
            if (const auto nodeIt = m_NodeLookup.find(name); nodeIt != m_NodeLookup.end() && nodeIt->second)
            {
                const auto declarationsIt = m_PassAccessDeclarations.find(name);
                result.Add(NodeSubmissionInfo{
                    .NodeName = name,
                    .DeclaresResources = declarationsIt != m_PassAccessDeclarations.end() &&
                                         !declarationsIt->second.IsEmpty(),
                    .WorkType = nodeIt->second->GetPassWorkType(),
                    .AsyncComputeCandidate = nodeIt->second->IsAsyncComputeCandidate(),
                });
            }
        };

        RGTransparentStringSet visited;
        visited.reserve(m_InsertionOrder.Num());

        for (const auto& name : m_InsertionOrder)
        {
            appendEntryInfo(name.ToView());
            visited.insert(name.ToStdString());
        }

        for (const auto& [name, node] : m_NodeLookup)
        {
            if (!visited.contains(name))
                appendEntryInfo(name);
        }

        return result;
    }

    bool RenderGraph::UpdateDependencyGraph()
    {
        OLO_PROFILE_FUNCTION();

        m_ExecutionOrder.Reset();

        // Iterative DFS-based topological sort. Previously this used a
        // recursive std::function<bool(const std::string&)>, which heap-
        // allocates per call and was the slower of the two topo sorts that
        // run back-to-back here (UpdateDependencyGraph + HoistComputePasses).
        // The explicit stack avoids the allocation and call-frame overhead.
        RGTransparentStringSet visited;
        RGTransparentStringSet inProgress;

        struct Frame
        {
            std::string_view Node;
            std::size_t NextDepIdx;
        };
        std::vector<Frame> stack;
        stack.reserve(m_InsertionOrder.Num());

        // Read before the visitor: it also walks each node's dependencies in
        // reverse, so a dependency subtree is not emitted in registration
        // order either.
        const bool reverseTieBreak = Levers::RenderGraphReverseTieBreak();
        const auto visit = [this, &visited, &inProgress, &stack, reverseTieBreak](std::string_view root) -> bool
        {
            if (visited.contains(root))
                return true;

            stack.push_back(Frame{ root, 0u });
            inProgress.insert(std::string(root));

            while (!stack.empty())
            {
                auto& frame = stack.back();
                const auto nodeName = frame.Node;

                const auto depIt = m_Dependencies.find(nodeName);
                const bool hasDeps = depIt != m_Dependencies.end();
                const auto* deps = hasDeps ? &depIt->second : nullptr;

                if (deps && frame.NextDepIdx < deps->Num())
                {
                    const auto depIndex = reverseTieBreak ? deps->Num() - 1 - static_cast<i64>(frame.NextDepIdx) : static_cast<i64>(frame.NextDepIdx);
                    ++frame.NextDepIdx;
                    const auto& dep = (*deps)[depIndex];
                    if (inProgress.contains(dep))
                    {
                        OLO_CORE_ERROR("RenderGraph::UpdateDependencyGraph: Cycle detected in graph!");
                        return false;
                    }
                    if (visited.contains(dep))
                        continue;

                    inProgress.insert(dep.ToStdString());
                    stack.push_back(Frame{ dep.ToView(), 0u });
                    continue;
                }

                // All dependencies processed — emit this node in post-order.
                visited.insert(std::string(nodeName));
                if (const auto inProgressIt = inProgress.find(nodeName); inProgressIt != inProgress.end())
                    inProgress.erase(inProgressIt);
                m_ExecutionOrder.Add(nodeName);
                stack.pop_back();
            }

            return true;
        };

        // Visit all nodes in insertion order so ties are broken
        // deterministically (independent of std::unordered_map hashing).
        //
        // Levers::RenderGraphReverseTieBreak visits them in REVERSE instead
        // (#1331): still a valid topological order, but every pair of passes
        // no edge orders now runs the other way round. A frame that changes
        // under it depended on registration order somewhere, which is an
        // undeclared edge.
        const auto visitRoot = [&](const FString& name) -> bool
        {
            if (!ContainsGraphEntry(name.ToView()) || visited.contains(name))
                return true;
            if (visit(name.ToView()))
                return true;
            OLO_CORE_ERROR("RenderGraph::UpdateDependencyGraph: Failed to build execution order!");
            m_ExecutionOrder.Reset();
            return false;
        };
        if (reverseTieBreak)
        {
            for (auto it = m_InsertionOrder.rbegin(); it != m_InsertionOrder.rend(); ++it)
            {
                if (!visitRoot(*it))
                    return false;
            }
        }
        else
        {
            for (const auto& name : m_InsertionOrder)
            {
                if (!visitRoot(name))
                    return false;
            }
        }

        if (Levers::RenderGraphDiagnostics())
            OLO_CORE_TRACE("RenderGraph execution order updated with {} nodes", m_ExecutionOrder.Num());

        // Hoist independent AsyncComputeCandidate passes before graphics.
        HoistComputePasses();

        return true;
    }

    void RenderGraph::HoistComputePasses()
    {
        OLO_PROFILE_FUNCTION();

        // Only Setup-active prepared nodes influence grouping. Disabled nodes
        // have empty declarations and must not postpone useful work indefinitely.
        RGTransparentStringMap<RenderGraphNode*> recordingCandidates;
        bool hasCandidate = false;
        for (const auto& name : m_ExecutionOrder)
        {
            hasCandidate = hasCandidate || IsGraphEntryAsyncComputeCandidate(name.ToView());
            const auto node = m_NodeLookup.find(name);
            const auto accesses = m_PassAccessDeclarations.find(name);
            if (node != m_NodeLookup.end() && node->second &&
                node->second->IsEnabled() &&
                node->second->SupportsWholePassRecording() &&
                accesses != m_PassAccessDeclarations.end() && !accesses->second.IsEmpty())
                recordingCandidates.emplace(name, node->second.Raw());
        }
        if (!hasCandidate && recordingCandidates.size() < 2)
            return;

        // Modified Kahn's algorithm over m_ExecutionOrder:
        //   when multiple passes are simultaneously ready (in-degree == 0),
        //   all AsyncComputeCandidate passes are drained before any graphics
        //   pass advances.  The result is still a valid topological order.
        std::unordered_set<std::string_view> passSet;
        passSet.reserve(m_ExecutionOrder.Num());
        for (const auto& name : m_ExecutionOrder)
            passSet.insert(name.ToView());

        RGTransparentStringMap<u32> inDegree;
        RGTransparentStringMap<TArray64<FString>> successors;
        inDegree.reserve(m_ExecutionOrder.Num());

        for (const auto& name : m_ExecutionOrder)
        {
            inDegree.emplace(name, 0u);
            auto it = m_Dependencies.find(name);
            if (it == m_Dependencies.end())
                continue;
            for (const auto& dep : it->second)
            {
                if (!passSet.contains(dep.ToView()))
                    continue;
                successors[dep.ToStdString()].Add(name);
                ++inDegree[std::string(name)];
            }
        }

        // Augment the local inDegree / successors with resource-access-derived
        // edges so that the hoist does not move a compute pass before a pass
        // that produces one of its inputs.  This is necessary because derived
        // edges are not always present in m_Dependencies at the time this
        // function is called (e.g. from ValidateResourceHazards before the
        // first BuildFrameGraph run has added them).
        {
            // Build lastWriter from the authoritative declaration source for
            // each pass. After BuildFrameGraph(), passes that participated in
            // setup own a compiled access entry (possibly empty), so their
            // legacy static declarations must not leak back into scheduler
            // ordering. Fall back to static declarations only for pre-build /
            // legacy-only paths that have no compiled access entry at all.
            RGTransparentStringMap<std::string> lastWriter;
            lastWriter.reserve(m_ExecutionOrder.Num() * 4u);

            for (const auto& prodName : m_ExecutionOrder)
            {
                if (const auto* accesses = FindPassAccessDeclarations(m_PassAccessDeclarations, prodName.ToView()))
                {
                    for (const auto& access : *accesses)
                    {
                        if (access.IsWrite && !access.ResourceName.IsEmpty())
                            lastWriter[access.ResourceName.ToStdString()] = std::string(prodName);
                    }
                }
            }

            // For each pass, add an implicit producer→consumer edge for every
            // resource it reads whose last writer is a different pass.
            for (const auto& consName : m_ExecutionOrder)
            {
                auto addImplicitEdge = [&consName, &passSet, &successors, &inDegree](std::string_view producer)
                {
                    if (producer == consName || !passSet.contains(producer))
                        return;
                    // Skip if the edge is already present to avoid double-counting.
                    auto& succVec = successors[std::string(producer)];
                    if (std::ranges::find(succVec, consName) != succVec.end())
                        return;
                    succVec.Add(consName);
                    ++inDegree[consName.ToStdString()];
                };

                if (const auto* accesses = FindPassAccessDeclarations(m_PassAccessDeclarations, consName.ToView()))
                {
                    for (const auto& access : *accesses)
                    {
                        if (!access.IsWrite && !access.ResourceName.IsEmpty())
                        {
                            if (const auto wIt = lastWriter.find(access.ResourceName);
                                wIt != lastWriter.end())
                            {
                                addImplicitEdge(wIt->second);
                            }
                        }
                    }
                }
            }
        }

        std::deque<FString> computeReady;
        std::deque<FString> graphicsReady;

        auto classify = [this, &computeReady, &graphicsReady](std::string_view passName)
        {
            if (IsGraphEntryAsyncComputeCandidate(passName))
                computeReady.push_back(FString(passName));
            else
                graphicsReady.push_back(FString(passName));
        };

        for (const auto& name : m_ExecutionOrder)
        {
            if (inDegree[std::string(name)] == 0)
                classify(name.ToView());
        }

        TArray64<FString> reordered;
        reordered.Reserve(m_ExecutionOrder.Num());

        const auto emit = [&](std::string_view name)
        {
            auto& ready = IsGraphEntryAsyncComputeCandidate(name) ? computeReady : graphicsReady;
            ready.erase(std::ranges::find(ready, name));
            reordered.Add(name);
            if (const auto successorsIt = successors.find(name); successorsIt != successors.end())
                for (const auto& successor : successorsIt->second)
                    if (--inDegree[successor.ToStdString()] == 0)
                        classify(successor.ToView());
        };
        while (!computeReady.empty() || !graphicsReady.empty())
        {
            std::vector<std::string> ready;
            ready.reserve(computeReady.size() + graphicsReady.size());
            for (const auto& readyName : computeReady)
                ready.emplace_back(readyName.ToView());
            for (const auto& readyName : graphicsReady)
                ready.emplace_back(readyName.ToView());
            std::vector<std::string> group;
            for (const auto& first : ready)
            {
                const auto candidate = recordingCandidates.find(first);
                if (candidate == recordingCandidates.end())
                    continue;
                group.clear();
                for (const auto& name : ready)
                {
                    const auto partner = recordingCandidates.find(name);
                    if (partner != recordingCandidates.end() &&
                        candidate->second->GetPassWorkType() == partner->second->GetPassWorkType() &&
                        IsGraphEntryAsyncComputeCandidate(first) == IsGraphEntryAsyncComputeCandidate(name))
                    {
                        group.push_back(name);
                        if (group.size() == 16)
                            break;
                    }
                }
                if (group.size() >= 2)
                    break;
            }
            if (group.size() >= 2)
            {
                // All members were ready before any was emitted: no member can
                // consume another. Unlock successors only after fixing this group.
                for (const auto& name : group)
                    emit(name);
                continue;
            }

            // A lone prepared pass may be independent of a producer which will
            // unlock its partner (depth/velocity upscale versus particle color).
            // Advance that ordinary work first. If only prepared nodes remain,
            // drain the first one to guarantee progress and preserve dependencies.
            //
            // This deferral applies to a prepared COMPUTE pass too, and there it
            // also grows the async batch rather than splitting it: waiting for
            // the partner is what makes the candidates contiguous, which is the
            // run GetAsyncComputeBatches partitions on
            // (SchedulingGroupsEarlyComputeWithLaterReadyPeersAndDrainsDisabledNodes
            // pins exactly that).
            const auto ordinary = std::ranges::find_if(ready, [&](const auto& name)
                                                       { return !recordingCandidates.contains(name); });
            emit(ordinary != ready.end() ? *ordinary : ready.front());
        }

        // Commit the reordered sequence only when it's complete.
        // Defensive guard: the DFS above already validated no cycles, but
        // be conservative in case of any unforeseen edge case.
        if (reordered.Num() == m_ExecutionOrder.Num())
        {
            // Every edge this function derived must still point forwards.
            //
            // The size check above only proves no pass was dropped or
            // duplicated, which is what a cycle looks like — it says nothing
            // about the ORDER, and both new emission paths (a group emitted as
            // a block, a lone candidate deferred behind ordinary work) move
            // passes past each other. A bookkeeping slip in either — a
            // successor whose in-degree was decremented twice, a group member
            // that was not in fact ready — produces a complete sequence with a
            // consumer ahead of its producer, which this catches and the size
            // check does not.
            //
            // Note the scope: the guarantee is over the edges in `successors`,
            // which are m_Dependencies plus the last-writer edges derived
            // above. An ordering that only ever existed as registration order,
            // with no edge to express it, is outside what any check here can
            // see — that is what DependsOnPass is for.
#if !defined(OLO_DIST)
            {
                std::unordered_map<std::string_view, sizet> position;
                position.reserve(reordered.Num());
                for (sizet index = 0; index < reordered.Num(); ++index)
                    position.emplace(reordered[index], index);
                for (const auto& [producer, consumers] : successors)
                {
                    const auto producerAt = position.find(producer);
                    if (producerAt == position.end())
                        continue;
                    for (const auto& consumer : consumers)
                    {
                        const auto consumerAt = position.find(consumer.ToView());
                        OLO_CORE_ASSERT(consumerAt == position.end() || producerAt->second < consumerAt->second,
                                        "RenderGraph reorder placed a consumer before its producer");
                    }
                }
            }
#endif
            m_ExecutionOrder = std::move(reordered);
            if (Levers::RenderGraphDiagnostics())
                OLO_CORE_TRACE("RenderGraph: Compute-hoist applied to execution order");
        }
    }

    // Async-compute batch query.
    // Partitions the hoisted execution order into contiguous runs of
    // AsyncComputeCandidate passes.  Each batch records the non-batch passes
    // it must wait for (WaitNodes) and the non-batch passes that must wait
    // for it (SignalNodes) — the fence-sync metadata needed by explicit-
    // barrier backends (Vulkan semaphores, DX12 fence Signal/Wait).
    TArray64<RenderGraph::AsyncComputeBatch> RenderGraph::GetAsyncComputeBatches() const
    {
        return RenderGraphSubmissionPlan::ComputeBatches({
            .ExecutionOrder = { m_ExecutionOrder.GetData(), static_cast<sizet>(m_ExecutionOrder.Num()) },
            .Dependencies = m_Dependencies,
            .PassAccessDeclarations = m_PassAccessDeclarations,
            .IsGraphEntryAsyncComputeCandidate = [this](std::string_view name)
            { return IsGraphEntryAsyncComputeCandidate(name); },
        });
    }

    // Submission-plan IR.
    // Merges the hoisted execution order, the barrier plan, and the
    // async-compute batch boundaries into a single linearised
    // command stream that a backend can replay without touching the graph.
    TArray64<RenderGraph::SubmissionCommand> RenderGraph::GetSubmissionPlan() const
    {
        return BuildSubmissionPlan(Levers::RenderGraphSequential());
    }

    TArray64<RenderGraph::SubmissionCommand> RenderGraph::BuildSubmissionPlan(const bool sequential) const
    {
        // Delegate to the extracted submission-plan module.
        // GetAsyncComputeBatches itself delegates; here we just plumb the
        // results into the IR builder.
        const auto batches = GetAsyncComputeBatches();
        // Derive the transition records once so every emitted
        // MemoryBarrier command carries its per-resource transitions for the
        // explicit-barrier backend (GL ignores them; ADR 0011 §1.5).
        const auto transitions = GetResourceTransitions();
        return RenderGraphSubmissionPlan::BuildPlan({
            .ExecutionOrder = { m_ExecutionOrder.GetData(), static_cast<sizet>(m_ExecutionOrder.Num()) },
            .Dependencies = m_Dependencies,
            .PlannedBarriers = { m_PlannedBarriers.GetData(), static_cast<sizet>(m_PlannedBarriers.Num()) },
            .Transitions = std::span<const ResourceTransition>(transitions.GetData(), static_cast<sizet>(transitions.Num())),
            .Batches = std::span<const AsyncComputeBatch>(batches.GetData(), static_cast<sizet>(batches.Num())),
            .EnableSplitBarriers = !sequential,
            .GetPassWorkType = [this](std::string_view passName)
            { return GetGraphEntryWorkType(passName); },
            .ResolveNodePointer = [this](std::string_view passName) -> RenderGraphNode*
            {
                if (auto nodeIt = m_NodeLookup.find(passName); nodeIt != m_NodeLookup.end() && nodeIt->second)
                    return const_cast<RenderGraphNode*>(nodeIt->second.Raw());
                return nullptr;
            },
            .IsPassReachable = [this](std::string_view passName)
            { return IsPassReachable(passName); },
        });
    }

    // -------------------------------------------------------------------
    // Explicit resource transition records
    // -------------------------------------------------------------------
    TArray64<RenderGraph::ResourceTransition> RenderGraph::GetResourceTransitions() const
    {
        // Delegate to the extracted barrier-planner module.
        return RenderGraphBarrierPlanner::BuildResourceTransitions({
            .PlannedBarriers = { m_PlannedBarriers.GetData(), static_cast<sizet>(m_PlannedBarriers.Num()) },
            .ExecutionOrder = { m_ExecutionOrder.GetData(), static_cast<sizet>(m_ExecutionOrder.Num()) },
            .PassAccessDeclarations = m_PassAccessDeclarations,
            .GetPassWorkType = [this](std::string_view passName)
            { return GetGraphEntryWorkType(passName); },
        });
    }

    TArray64<RHI::Barrier> RenderGraph::ResolveTransitionsToBarriers(std::span<const ResourceTransition> transitions) const
    {
        OLO_PROFILE_FUNCTION();

        TArray64<RHI::Barrier> barriers;
        barriers.Reserve(transitions.size());

        // Version-aliased names (SceneColor@Pass) refer to the SAME physical
        // resource as their source — follow the chain with the same depth
        // guard the transient planner uses.
        const auto canonicalName = [this](std::string_view name) -> std::string_view
        {
            std::string_view current = name;
            for (u32 depth = 0; depth < kMaxVersionAliasDepth; ++depth)
            {
                const auto it = m_VersionAliasTargets.find(current);
                if (it == m_VersionAliasTargets.end() || it->second.IsEmpty())
                    break;
                current = it->second.ToView();
            }
            return current;
        };

        const auto toQueueType = [](const QueueLane lane) -> RHI::QueueType
        {
            switch (lane)
            {
                case QueueLane::Compute:
                    return RHI::QueueType::Compute;
                case QueueLane::Copy:
                    return RHI::QueueType::Transfer;
                case QueueLane::Graphics:
                    return RHI::QueueType::Graphics;
            }

            return RHI::QueueType::Graphics;
        };

        const auto toRHIRange = [](const RGSubresourceRange& range) -> RHI::SubresourceRange
        {
            // Slices are dropped: VkImageSubresourceRange has no slice
            // granularity (a 3D image transitions per-mip at most), so the
            // RHI form is API-faithful without them. Aspect stays at the
            // default — see the header comment.
            RHI::SubresourceRange out;
            out.BaseMip = range.BaseMip;
            out.MipCount = (range.MipCount == ~0u) ? RHI::SubresourceRange::AllRemaining : range.MipCount;
            out.BaseLayer = range.BaseLayer;
            out.LayerCount = (range.LayerCount == ~0u) ? RHI::SubresourceRange::AllRemaining : range.LayerCount;
            return out;
        };

        for (const auto& transition : transitions)
        {
            const auto& name = canonicalName(transition.ResourceName.ToView());

            RHI::Barrier prototype;
            prototype.Range = toRHIRange(transition.Range);
            prototype.Before = transition.FromAccess;
            prototype.After = transition.ToAccess;
            prototype.ReadWhileAttached = transition.ReadWhileAttached;
            prototype.IsCrossQueue = transition.IsCrossLane;
            prototype.SourceQueue = toQueueType(transition.ProducerLane);
            prototype.DestQueue = toQueueType(transition.ConsumerLane);

            // Texture?
            if (const auto texIt = m_TextureHandlesByName.find(name); texIt != m_TextureHandlesByName.end())
            {
                const u32 slot = texIt->second.Index;
                if (slot < static_cast<sizet>(m_PhysicalTextures.Num()) && m_PhysicalTextures[slot].Handle.IsValid())
                {
                    prototype.Resource = m_PhysicalTextures[slot].Handle;
                    barriers.Add(prototype);
                }
                // A native-only import cannot answer in the identity currency;
                // the GL flags path still synchronises it. Skipped, not an
                // error (see the header comment).
                continue;
            }

            // Framebuffer? One barrier per attachment that can answer in the
            // identity currency — the backend derives each attachment's
            // aspect/layout from its own image format.
            if (const auto fbIt = m_FramebufferHandlesByName.find(name); fbIt != m_FramebufferHandlesByName.end())
            {
                const u32 slot = fbIt->second.Index;
                if (slot < static_cast<sizet>(m_PhysicalFramebuffers.Num()) && m_PhysicalFramebuffers[slot].FB)
                {
                    const auto& fb = m_PhysicalFramebuffers[slot].FB;
                    const auto& spec = fb->GetSpecification();
                    u32 colorIndex = 0;
                    bool hasDepth = false;
                    for (const auto& attachment : spec.Attachments.Attachments)
                    {
                        const bool isDepth = attachment.TextureFormat == FramebufferTextureFormat::DEPTH24STENCIL8 ||
                                             attachment.TextureFormat == FramebufferTextureFormat::DEPTH_COMPONENT32F;
                        if (isDepth)
                        {
                            hasDepth = true;
                            continue;
                        }
                        if (const auto handle = fb->GetColorAttachmentHandle(colorIndex); handle.IsValid())
                        {
                            auto barrier = prototype;
                            barrier.Resource = handle;
                            barriers.Add(barrier);
                        }
                        ++colorIndex;
                    }
                    if (hasDepth)
                    {
                        if (const auto handle = fb->GetDepthAttachmentHandle(); handle.IsValid())
                        {
                            auto barrier = prototype;
                            barrier.Resource = handle;
                            barriers.Add(barrier);
                        }
                    }
                }
                continue;
            }

            // Buffer?
            if (const auto bufIt = m_BufferHandlesByName.find(name); bufIt != m_BufferHandlesByName.end())
            {
                const u32 slot = bufIt->second.Index;
                if (slot < static_cast<sizet>(m_PhysicalBuffers.Num()) && m_PhysicalBuffers[slot].Handle.IsValid())
                {
                    prototype.Resource = m_PhysicalBuffers[slot].Handle;
                    barriers.Add(prototype);
                }
                continue;
            }
        }

        return barriers;
    }

    TArray64<RenderGraph::ResourceLifetime> RenderGraph::GetResourceLifetimes() const
    {
        // ----------------------------------------------------------------
        // Unified resource lifetime records.
        //
        // For every registered resource we walk the pass execution order and
        // inspect m_PassAccessDeclarations to find:
        //   • the FIRST write  (producer; "external" when import-only)
        //   • the LAST  read   (last consumer; "" when write-only)
        //
        // Flags (IsImported / IsExtracted / IsHistory / IsTransient /
        // HasExternalBacking) are derived from the internal data structures
        // that the graph already maintains.
        // ----------------------------------------------------------------

        // --- Build auxiliary lookup sets --------------------------------

        // Extracted: resources with a pending TextureExtract or
        // FramebufferExtract callback.  Resolve handles → names.
        RGTransparentStringSet extractedNames;
        extractedNames.reserve(static_cast<sizet>(m_TextureExtracts.Num()) +
                               static_cast<sizet>(m_FramebufferExtracts.Num()) +
                               m_TemporalHistoryContracts.Num() +
                               m_ExternalTextureSinkContracts.Num());
        for (auto* node = m_TextureExtracts.GetHead(); node; node = node->GetNextNode())
        {
            const auto& ex = node->GetValue();
            const auto n = GetResourceName(ex.Handle);
            if (!n.IsEmpty())
                extractedNames.emplace(n);
        }
        for (auto* node = m_FramebufferExtracts.GetHead(); node; node = node->GetNextNode())
        {
            const auto& ex = node->GetValue();
            const auto n = GetResourceName(ex.Handle);
            if (!n.IsEmpty())
                extractedNames.emplace(n);
        }
        for (const auto& contract : m_TemporalHistoryContracts)
        {
            if (!contract.SourceResource.IsEmpty())
                extractedNames.insert(contract.SourceResource.ToStdString());
        }
        for (const auto& contract : m_ExternalTextureSinkContracts)
        {
            if (!contract.SourceResource.IsEmpty())
                extractedNames.insert(contract.SourceResource.ToStdString());
        }

        // History: resources listed as HistoryResource in any temporal
        // contract (they are imported from the previous frame).
        RGTransparentStringSet historyNames;
        historyNames.reserve(m_TemporalHistoryContracts.Num());
        for (const auto& contract : m_TemporalHistoryContracts)
            historyNames.insert(contract.HistoryResource.ToStdString());

        // --- Build pass-order index map ---------------------------------
        RGTransparentStringMap<u32> passOrderIdx;
        passOrderIdx.reserve(m_ExecutionOrder.Num());
        for (u32 i = 0; i < static_cast<u32>(m_ExecutionOrder.Num()); ++i)
            passOrderIdx.emplace(m_ExecutionOrder[i], i);

        // --- Produce one ResourceLifetime per registered resource -------
        // GetRegisteredResources() ensures the registry is lazily built before
        // we iterate — do NOT access m_RegisteredResources directly here.
        const auto& registeredResources = GetRegisteredResources();
        TArray64<ResourceLifetime> lifetimes;
        lifetimes.Reserve(registeredResources.size());

        for (const auto& info : registeredResources)
        {
            ResourceLifetime lt;
            lt.ResourceName = info.Name.ToStdString();
            lt.IsImported = IsImportedResource(info.Name.ToView());
            lt.IsExtracted = extractedNames.contains(info.Name.ToStdString());
            lt.IsHistory = historyNames.contains(info.Name.ToStdString());
            lt.IsTransient = IsTransientResource(info.Name.ToView());
            lt.HasExternalBacking = IsExternallyBackedTransientResource(info.Name.ToView());

            // Walk the execution order to find first write and last read.
            for (u32 i = 0; i < static_cast<u32>(m_ExecutionOrder.Num()); ++i)
            {
                const auto& passName = m_ExecutionOrder[i];
                const auto dit = m_PassAccessDeclarations.find(passName);
                if (dit == m_PassAccessDeclarations.end())
                    continue;

                for (const auto& decl : dit->second)
                {
                    if (decl.ResourceName != info.Name.ToView())
                        continue;

                    if (decl.IsWrite)
                    {
                        // Record the FIRST write only.
                        if (i < lt.FirstWritePassIndex)
                        {
                            lt.FirstWritePassIndex = i;
                            lt.FirstWritePass = passName;
                            lt.FirstWriteUsage = decl.WriteUsage;
                        }
                    }
                    else
                    {
                        // Record the LAST read (keep updating on every new read).
                        if (lt.LastReadPassIndex == std::numeric_limits<u32>::max() || i >= lt.LastReadPassIndex)
                        {
                            lt.LastReadPassIndex = i;
                            lt.LastReadPass = passName;
                            lt.LastReadUsage = decl.ReadUsage;
                        }
                    }
                }
            }

            // If no write was found the resource is import-only.
            if (lt.FirstWritePassIndex == std::numeric_limits<u32>::max())
                lt.FirstWritePass = "external";

            lifetimes.Add(std::move(lt));
        }

        return lifetimes;
    }

    void RenderGraph::LogSubmissionPlanIfChanged()
    {
        if (!Levers::RenderGraphDiagnostics())
            return;

        std::string digest;
        RGTransparentStringMap<u32> passIndexByName;
        passIndexByName.reserve(m_CachedSubmissionPlan.Num());

        u32 passIndex = 0;
        for (const auto& cmd : m_CachedSubmissionPlan)
        {
            if (cmd.CommandKind != SubmissionCommand::Kind::Pass)
                continue;

            if (!digest.empty())
                digest += " -> ";

            if (IsPassReachable(cmd.NodeName.ToView()))
            {
                digest += cmd.NodeName.ToView();
            }
            else
            {
                digest += "(";
                digest += cmd.NodeName.ToView();
                digest += ":culled)";
            }

            passIndexByName.emplace(cmd.NodeName, passIndex++);
        }

        if (digest.empty())
            digest = "<empty>";

        // Include the scheduling edge IR in the diagnostic identity. Without
        // this, toggling OLO_RENDERGRAPH_SEQUENTIAL leaves the pass-only
        // digest unchanged and hides the one difference the bisection lever
        // is supposed to expose.
        std::string fenceDigest;
        for (const auto& cmd : m_CachedSubmissionPlan)
        {
            if (cmd.CommandKind != SubmissionCommand::Kind::FenceSignal)
                continue;
            for (const auto& edge : cmd.FenceEdges)
            {
                if (!fenceDigest.empty())
                    fenceDigest += ", ";
                fenceDigest += edge.ProducerPass.ToView();
                fenceDigest += " => ";
                fenceDigest += edge.ConsumerPass.ToView();
            }
        }
        digest += fenceDigest.empty() ? " | fences:sequential" : " | fences:" + fenceDigest;

        if (digest == m_LastLoggedSubmissionPlanDigest)
            return;

        OLO_CORE_TRACE("RenderGraph submission plan: {}", digest);

        const auto passIndexLabel = [&passIndexByName](std::string_view passName) -> std::string
        {
            if (const auto it = passIndexByName.find(std::string(passName)); it != passIndexByName.end())
                return "#" + std::to_string(it->second);
            return "n/a";
        };

        if (passIndexByName.contains("SSAOPass") || passIndexByName.contains("GTAOPass") ||
            passIndexByName.contains("AOApplyPass"))
        {
            OLO_CORE_TRACE("RenderGraph AO/Post order: SSAO={}, GTAO={}, AOApply={}, Bloom={}, ToneMap={}, Vignette={}, FXAA={}, SelectionOutline={}, UIComposite={}, Final={}",
                           passIndexLabel("SSAOPass"),
                           passIndexLabel("GTAOPass"),
                           passIndexLabel("AOApplyPass"),
                           passIndexLabel("BloomPass"),
                           passIndexLabel("ToneMapPass"),
                           passIndexLabel("VignettePass"),
                           passIndexLabel("FXAAPass"),
                           passIndexLabel("SelectionOutlinePass"),
                           passIndexLabel("UICompositePass"),
                           passIndexLabel("FinalPass"));
        }

        m_LastLoggedSubmissionPlanDigest = std::move(digest);
    }

    void RenderGraph::ResolveFinalPass()
    {
        OLO_PROFILE_FUNCTION();

        if (!m_HasExplicitFinalPass)
        {
            m_FinalPassName.Reset();
            return;
        }

        if (m_FinalPassName.IsEmpty())
        {
            OLO_CORE_WARN("RenderGraph: explicit final pass not set");
        }
    }

    void RenderGraph::ComputeReachability()
    {
        OLO_PROFILE_FUNCTION();

        m_ReachablePasses.clear();
        m_CulledPasses.Reset();

        if (m_HasExplicitFinalPass && m_FinalPassName.IsEmpty())
        {
            OLO_CORE_WARN("ComputeReachability: final pass not set; all passes marked reachable");
        }

        // Gather extraction / temporal-history / external-sink resource roots
        // for the BFS. The reachability module needs only resource names; we
        // filter stale handles and skip empty contract entries here.
        TArray64<FString> extractedResourceNames;
        extractedResourceNames.Reserve(static_cast<sizet>(m_TextureExtracts.Num()) + static_cast<sizet>(m_FramebufferExtracts.Num()) +
                                       m_TemporalHistoryContracts.Num() + m_ExternalTextureSinkContracts.Num());
        for (auto* node = m_TextureExtracts.GetHead(); node; node = node->GetNextNode())
        {
            const auto& extract = node->GetValue();
            if (!IsTextureHandleCurrent(extract.Handle))
                continue;
            auto name = std::string(GetResourceName(extract.Handle));
            if (!name.empty())
                extractedResourceNames.Add(FString(name));
        }
        for (auto* node = m_FramebufferExtracts.GetHead(); node; node = node->GetNextNode())
        {
            const auto& extract = node->GetValue();
            if (!IsFramebufferHandleCurrent(extract.Handle))
                continue;
            auto name = std::string(GetResourceName(extract.Handle));
            if (!name.empty())
                extractedResourceNames.Add(FString(name));
        }
        for (const auto& contract : m_TemporalHistoryContracts)
        {
            if (!contract.SourceResource.IsEmpty())
                extractedResourceNames.Add(contract.SourceResource);
        }
        for (const auto& contract : m_ExternalTextureSinkContracts)
        {
            if (!contract.SourceResource.IsEmpty())
                extractedResourceNames.Add(contract.SourceResource);
        }
        // Frame-epilogue reads (#1331): read after Execute, so their writers
        // are roots exactly like an extraction's.
        for (const auto& epilogueRead : m_FrameEpilogueReads)
            extractedResourceNames.Add(epilogueRead.Resource);

        TArray64<FString> sideEffectingPasses;
        for (const auto& passName : m_InsertionOrder)
        {
            if (IsGraphEntrySideEffecting(passName.ToView()))
                sideEffectingPasses.Add(passName);
        }

        // Delegate the BFS / iterative read→writer expansion to the
        // RenderGraphReachability module.
        m_ReachablePasses = RenderGraphReachability::ComputeReachableSet({
            .HasExplicitFinalPass = m_HasExplicitFinalPass,
            .FinalPassName = m_FinalPassName.ToView(),
            .InsertionOrder = { m_InsertionOrder.GetData(), static_cast<sizet>(m_InsertionOrder.Num()) },
            .PassAccessDeclarations = m_PassAccessDeclarations,
            .Dependencies = m_Dependencies,
            .ExtractedResourceNames = std::span<const FString>(extractedResourceNames.GetData(), static_cast<sizet>(extractedResourceNames.Num())),
            .SeedPasses = std::span<const FString>(sideEffectingPasses.GetData(), static_cast<sizet>(sideEffectingPasses.Num())),
            .OrderingOnlyEdges = &m_OrderingOnlyEdges,
        });

        // Refresh contract metadata (depends on m_ReachablePasses) before the
        // culling sweep so any contract that lost its producer is reported.
        RefreshTemporalHistoryContracts();
        RefreshExternalTextureSinkContracts();

        // Sweep: passes not reachable but side-effecting (Present / Readback /
        // NeverCull / ExternalSideEffect) come back into the reachable set so
        // their side effects still run; everything else lands in m_CulledPasses.
        for (const auto& passName : m_InsertionOrder)
        {
            if (m_ReachablePasses.contains(passName))
                continue;

            if (IsGraphEntrySideEffecting(passName.ToView()))
            {
                m_ReachablePasses.insert(passName.ToStdString());
                if (Levers::RenderGraphDiagnostics())
                    OLO_CORE_TRACE("Pass '{}' is unreachable but has side effects; keeping it", passName.ToView());
            }
            else
            {
                m_CulledPasses.Add(passName);
            }
        }

        m_CulledPasses.Sort();

        std::string digest;
        for (const auto& passName : m_CulledPasses)
        {
            if (!digest.empty())
                digest += ",";
            digest += passName.ToView();
        }
        if (digest.empty())
            digest = "<none>";

        if (digest != m_LastLoggedCulledPassDigest)
        {
            if (Levers::RenderGraphDiagnostics())
                OLO_CORE_TRACE("RenderGraph culled passes changed: {}", digest);
            m_LastLoggedCulledPassDigest = std::move(digest);
        }
    }

    MemoryBarrierFlags RenderGraph::ResolveProducerBarrierFlags(const RGWriteUsage usage)
    {
        return RenderGraphBarrierPlanner::ResolveProducerBarrierFlags(usage);
    }

    MemoryBarrierFlags RenderGraph::ResolveConsumerBarrierFlags(const RGReadUsage usage)
    {
        return RenderGraphBarrierPlanner::ResolveConsumerBarrierFlags(usage);
    }

    void RenderGraph::ComputeBarrierPlan()
    {
        OLO_PROFILE_FUNCTION();

        // Delegate to the extracted barrier-planner module.
        // The module is backend-agnostic: it consumes the compiled-frame access
        // declarations + execution order, produces a `PlannedBarrier` list and
        // a per-pass barrier-flag map. The OpenGL backend then translates the
        // flags to `glMemoryBarrier` bits via the abstract
        // `RGCommandContext::MemoryBarrier(flags)` entry point.
        auto plan = RenderGraphBarrierPlanner::ComputePlan({
            .ExecutionOrder = { m_ExecutionOrder.GetData(), static_cast<sizet>(m_ExecutionOrder.Num()) },
            .PassAccessDeclarations = m_PassAccessDeclarations,
            .IsPassReachable = [this](std::string_view passName)
            { return IsPassReachable(passName); },
        });

        m_PlannedBarriers = std::move(plan.PlannedBarriers);
        m_PassBarrierFlags = std::move(plan.PassBarrierFlags);
        m_BarrierDiagnostics = std::move(plan.Diagnostics);
    }

    bool RenderGraph::IsPassReachable(std::string_view passName) const
    {
        return m_ReachablePasses.contains(passName);
    }

    FramebufferSpecification RenderGraph::BuildFramebufferSpecification(const RGResourceDesc& desc,
                                                                        const std::string_view resourceName)
    {
        FramebufferSpecification spec;
        spec.Width = desc.Width;
        spec.Height = desc.Height;
        spec.Samples = std::max(desc.Samples, 1u);
        spec.SwapChainTarget = false;

        if (!desc.Attachments.IsEmpty())
        {
            // MRT path: build one attachment spec per entry in Attachments.
            TArray<FramebufferTextureSpecification> attachSpecs;
            attachSpecs.Reserve(desc.Attachments.Num());
            for (u32 attachmentIndex = 0u; const auto fmt : desc.Attachments)
            {
                const auto af = ToFramebufferFormat(fmt);
                if (af != FramebufferTextureFormat::None)
                {
                    attachSpecs.Add(FramebufferTextureSpecification{ af });
                }
                else
                {
                    // Unreachable while the planner's all_of gate
                    // holds (IsAllocatable rejects the whole
                    // descriptor), but the skip below RE-INDEXES
                    // every later attachment, so say so loudly if
                    // the two ever drift apart again (issue #772).
                    OLO_CORE_ERROR("RenderGraph: transient framebuffer '{}' declares attachment {} with "
                                   "RGResourceFormat {} which has no FramebufferTextureFormat — later "
                                   "attachments would re-index. Add the format to ToFramebufferFormat.",
                                   resourceName, attachmentIndex, static_cast<u32>(std::to_underlying(fmt)));
                }
                ++attachmentIndex;
            }
            if (!attachSpecs.IsEmpty())
            {
                spec.Attachments.Attachments = std::move(attachSpecs);
            }
        }
        else
        {
            // Single-attachment path (existing behaviour).
            const auto attachmentFormat = ToFramebufferFormat(desc.Format);
            if (attachmentFormat != FramebufferTextureFormat::None)
            {
                spec.Attachments = FramebufferAttachmentSpecification{
                    FramebufferTextureSpecification{ attachmentFormat }
                };
            }
        }
        return spec;
    }

    std::optional<FramebufferSpecification> RenderGraph::DescribeFramebuffer(const RGFramebufferHandle handle) const
    {
        FString name = GetResourceName(handle);
        if (name.IsEmpty())
            return std::nullopt;

        // A renamed version ("SceneColor@ForwardOverlayPass") is the same
        // physical storage as the resource it was versioned from.
        constexpr u32 kMaxAliasHops = 16u;
        for (u32 hop = 0; hop < kMaxAliasHops; ++hop)
        {
            const auto aliasIt = m_VersionAliasTargets.find(name);
            if (aliasIt == m_VersionAliasTargets.end())
                break;
            name = aliasIt->second;
        }

        // An imported framebuffer is described by the object the pass will
        // bind: its own specification is what the backend draws into, and an
        // import's descriptor is often left empty.
        const auto importedIt = m_ImportedResources.find(name);
        if (importedIt != m_ImportedResources.end())
        {
            if (const auto handleIt = m_FramebufferHandlesByName.find(name);
                handleIt != m_FramebufferHandlesByName.end() &&
                handleIt->second.Index < static_cast<sizet>(m_PhysicalFramebuffers.Num()))
            {
                if (const auto& framebuffer = m_PhysicalFramebuffers[handleIt->second.Index].FB)
                    return framebuffer->GetSpecification();
            }
        }

        if (const auto transientIt = m_TransientResourceDescs.find(name); transientIt != m_TransientResourceDescs.end())
            return BuildFramebufferSpecification(transientIt->second, name.ToView());

        // An import with no object behind it yet (an optional target), but a
        // descriptor that names formats.
        if (importedIt != m_ImportedResources.end() &&
            (!importedIt->second.Attachments.IsEmpty() || importedIt->second.Format != RGResourceFormat::Unknown))
        {
            return BuildFramebufferSpecification(importedIt->second, name.ToView());
        }
        return std::nullopt;
    }

    void RenderGraph::CollectDeclaredDraws(TArray<PipelineDrawDeclaration>& out) const
    {
        // Execution order, so the list (and its hash) is a function of the
        // compiled plan and not of a map's iteration order. A pass culled this
        // frame is INCLUDED: a pass with no work yet (no decal, no particle,
        // nothing rerouted to the overlay) is culled until its first work
        // arrives, and its pipelines are requested before that only if what
        // it would draw is already known. The skip gate (#1651) also reads a
        // lane's targets from here, in the frame BEFORE the lane's pass runs.
        for (const FString& passName : m_ExecutionOrder)
        {
            const auto it = m_PassDrawDeclarations.find(passName);
            if (it == m_PassDrawDeclarations.end())
                continue;
            for (const PipelineDrawDeclaration& draw : it->second)
                out.Add(draw);
        }
    }

    void RenderGraph::PublishDeclaredDraws()
    {
        if (m_PublishedDrawsDirty)
        {
            m_PublishedDraws.Empty();
            CollectDeclaredDraws(m_PublishedDraws);
            m_PublishedDrawsHash = HashDrawDeclarations(
                { m_PublishedDraws.GetData(), static_cast<sizet>(m_PublishedDraws.Num()) });
            m_PublishedDrawsDirty = false;
        }
        // Nothing declared and nothing published before: a graph with no
        // drawing pass has nothing to tell the backend.
        if (m_PublishedDraws.IsEmpty() && !m_HasPublishedDraws)
            return;
        // Every call, not only after a build: the backend may have forgotten
        // (a device restart, a cold restart in a test), and it answers an
        // unchanged hash with one lookup.
        RenderCommand::PublishDeclaredDraws(
            reinterpret_cast<u64>(this), { m_PublishedDraws.GetData(), static_cast<sizet>(m_PublishedDraws.Num()) },
            m_PublishedDrawsHash);
        m_HasPublishedDraws = true;
    }

    void RenderGraph::RetirePublishedDraws()
    {
        if (m_HasPublishedDraws)
            RenderCommand::RetireDeclaredDraws(reinterpret_cast<u64>(this));
        // Reset, not Empty: the copy holds the passes' shaders.
        m_PublishedDraws.Reset();
        m_PublishedDrawsHash = 0;
        m_PublishedDrawsDirty = true;
        m_HasPublishedDraws = false;
    }

    const TArray64<PipelineDrawDeclaration>* RenderGraph::GetDeclaredPassDraws(const std::string_view passName) const
    {
        const auto it = m_PassDrawDeclarations.find(passName);
        return it == m_PassDrawDeclarations.end() ? nullptr : &it->second;
    }

    bool RenderGraph::ContainsGraphEntry(std::string_view name) const
    {
        const auto key = std::string(name);
        return m_NodeLookup.contains(key);
    }

    bool RenderGraph::IsGraphEntryAsyncComputeCandidate(std::string_view name) const
    {
        if (const auto node = TryGetGraphEntryNode(name, m_NodeLookup))
            return node->IsAsyncComputeCandidate();

        return false;
    }

    bool RenderGraph::IsGraphEntrySideEffecting(std::string_view name) const
    {
        if (const auto node = TryGetGraphEntryNode(name, m_NodeLookup))
            return node->IsSideEffecting();

        return false;
    }

    RenderGraphPassWorkType RenderGraph::GetGraphEntryWorkType(std::string_view name) const
    {
        if (const auto node = TryGetGraphEntryNode(name, m_NodeLookup))
            return node->GetPassWorkType();

        return RenderGraphPassWorkType::Graphics;
    }

    bool RenderGraph::IsHistoryTextureResource(std::string_view resourceName) const
    {
        const auto handle = GetTextureHandle(resourceName);
        if (!handle.IsValid() || !IsTextureHandleCurrent(handle))
            return false;
        if (handle.Index >= static_cast<sizet>(m_PhysicalTextures.Num()))
            return false;
        return m_PhysicalTextures[handle.Index].IsHistory;
    }

    bool RenderGraph::IsImportedResource(std::string_view resourceName) const
    {
        if (resourceName.empty())
            return false;

        const auto stableName = std::string(resourceName);
        if (m_ImportedResources.contains(stableName))
            return true;

        if (const auto viewIt = m_TextureViewDefinitions.find(stableName);
            viewIt != m_TextureViewDefinitions.end() &&
            viewIt->second.ParentResource != stableName)
        {
            return IsImportedResource(viewIt->second.ParentResource.ToView());
        }

        return false;
    }

    bool RenderGraph::IsTransientResource(std::string_view resourceName) const
    {
        if (resourceName.empty())
            return false;

        const auto stableName = std::string(resourceName);
        if (m_TransientResourceDescs.contains(stableName))
            return true;

        if (const auto viewIt = m_TextureViewDefinitions.find(stableName);
            viewIt != m_TextureViewDefinitions.end() &&
            viewIt->second.ParentResource != stableName)
        {
            return IsTransientResource(viewIt->second.ParentResource.ToView());
        }

        return false;
    }

    bool RenderGraph::IsExternallyBackedTransientResource(std::string_view resourceName) const
    {
        if (resourceName.empty())
            return false;

        const auto stableName = std::string(resourceName);
        // Read-only lookup via Find — if the name was never interned, it
        // can't be in either set, so we can short-circuit to false.
        if (const u32 nameId = m_ResourceNames.Find(stableName); nameId != 0u)
        {
            if (m_ExternallyBackedTransientTextures.contains(nameId))
                return true;
            if (m_ExternallyBackedTransientFramebuffers.contains(nameId))
                return true;
        }

        if (const auto viewIt = m_TextureViewDefinitions.find(stableName);
            viewIt != m_TextureViewDefinitions.end())
        {
            if (!viewIt->second.BackingResource.IsEmpty() &&
                viewIt->second.BackingResource != stableName &&
                IsExternallyBackedTransientResource(viewIt->second.BackingResource.ToView()))
            {
                return true;
            }

            if (viewIt->second.ParentResource != stableName)
                return IsExternallyBackedTransientResource(viewIt->second.ParentResource.ToView());
        }

        return false;
    }

    bool RenderGraph::HasHistoryTextureSink(std::string_view historyResource) const
    {
        if (historyResource.empty())
            return false;

        return m_HistoryTextureSinks.contains(std::string(historyResource));
    }

    bool RenderGraph::IsExtractedAfterExecution(std::string_view resourceName) const
    {
        // A sink contract's SOURCE is read by FlushExtractions once every pass
        // has executed, so the transient planner must keep its backing alive to
        // the end of the frame rather than to its last pass access. Both
        // contract lists qualify for the same reason: they are DECLARED (Setup,
        // or a registration that outlives the frame) and cleared only on a
        // topology reset, so they are visible when the plan is computed.
        //
        // The per-frame `m_TextureExtracts` / `m_FramebufferExtracts` callback
        // lists are deliberately NOT consulted. They are filled during Execute,
        // which is after RebuildTransientPlan has already run for the frame, so
        // reading them here could only ever describe the PREVIOUS frame's
        // extractions — an answer that is wrong in both directions. A resource
        // extracted that way needs a declared contract (or a pass access that
        // spans the read), not a lookup the planner cannot see in time.
        // Compare against the CANONICAL name, because that is the key the
        // transient planner buckets lifetimes under. A contract records the
        // name of the handle it was given, and that is routinely a
        // WriteNewVersion rename — TAA extracts from `TAAColor@TAAPass` while
        // the planner tracks the lifetime of `TAAColor`. Matching raw strings
        // silently misses every versioned source, which is the majority of the
        // interesting ones.
        const auto canonical = [this](std::string_view name) -> std::string_view
        {
            std::string_view current = name;
            for (u32 depth = 0; depth < kMaxVersionAliasDepth; ++depth)
            {
                const auto aliasIt = m_VersionAliasTargets.find(current);
                if (aliasIt == m_VersionAliasTargets.end())
                {
                    return current;
                }
                current = aliasIt->second.ToView();
            }
            return current;
        };

        // A VIEW's storage is its parent's, and the planner tracks the parent:
        // TAA extracts its surface history from Velocity, which on the forward
        // paths is an attachment view of SceneColor (issue #1332). Without this
        // the framebuffer's lifetime ended at its last pass access and its slot
        // could go to a later same-descriptor framebuffer before the copy ran.
        const auto storageOf = [this, &canonical](std::string_view name) -> std::string
        {
            std::string current(canonical(name));
            for (u32 depth = 0; depth < kMaxVersionAliasDepth; ++depth)
            {
                const auto viewIt = m_TextureViewDefinitions.find(current);
                if (viewIt == m_TextureViewDefinitions.end())
                    break;
                const FString& next = viewIt->second.Kind == TextureViewKind::TextureMultisampleResolve
                                          ? viewIt->second.BackingResource
                                          : viewIt->second.ParentResource;
                if (next.IsEmpty())
                    break;
                current = std::string(canonical(next.ToView()));
            }
            return current;
        };
        const auto matches = [resourceName, &storageOf](const auto& contract)
        { return storageOf(contract.SourceResource.ToView()) == resourceName; };
        // A frame-epilogue read (#1331) is the same case: declared before the
        // plan, read after the last pass.
        const auto epilogueMatches = [resourceName, &storageOf](const FrameEpilogueRead& read)
        { return storageOf(read.Resource.ToView()) == resourceName; };
        return std::ranges::any_of(m_TemporalHistoryContracts, matches) ||
               std::ranges::any_of(m_ExternalTextureSinkContracts, matches) ||
               std::ranges::any_of(m_FrameEpilogueReads, epilogueMatches);
    }

    bool RenderGraph::IsResourceReachableForExtraction(std::string_view resourceName) const
    {
        if (resourceName.empty())
            return false;

        const auto* info = FindRegisteredResource(resourceName);
        if (!info)
            return true;
        if (info->Producers.IsEmpty())
            return true;

        for (const auto& producer : info->Producers)
        {
            if (m_ReachablePasses.contains(producer.ToStdString()))
                return true;
        }
        return false;
    }

    // =========================================================================
    // Resource-aware hazard validation
    // =========================================================================
    // Algorithm: walk passes in topological order, maintain a per-resource
    // state (last writer + live readers since that writer), and for every
    // declared access check that the current pass transitively depends on
    // any prior conflicting accesses.
    //
    // Transitive closure is built on-demand from m_Dependencies (which holds
    // every edge — ConnectPass + AddExecutionDependency both append here).
    bool RenderGraph::ValidateExecutionTopology()
    {
        if (!m_DependencyGraphDirty)
            return true;

        return UpdateDependencyGraph();
    }

    TArray64<RenderGraph::Hazard> RenderGraph::ValidateResourceHazards()
    {
        // Setup-time declarations only land in m_PassAccessDeclarations after
        // BuildFrameGraph runs each pass's Setup callback. Auto-build only
        // when the dependency graph is actually dirty so back-to-back calls
        // (or a caller that already ran BuildFrameGraph this frame) don't
        // pay for a redundant per-pass Setup rebuild — that double-build
        // was the cause of the 2026-05-12 Debug-mode FPS regression
        // (Renderer3DFrameExecution validates before Execute()).
        if (m_DependencyGraphDirty)
            BuildFrameGraph();
        return ValidateResourceHazardsInternal();
    }

    TArray64<RenderGraph::Hazard> RenderGraph::ValidateCompiledResourceHazards()
    {
        if (m_DependencyGraphDirty)
            BuildFrameGraph();
        return ValidateResourceHazardsInternal();
    }

    RenderGraphHazardValidator::PhysicalAccess RenderGraph::ResolvePhysicalAccessForValidation(
        std::string_view name, const RGSubresourceRange& range) const
    {
        using PhysicalAccess = RenderGraphHazardValidator::PhysicalAccess;
        PhysicalAccess result{ .Resource = FString(name), .Range = range };
        for (u32 depth = 0; depth < kMaxVersionAliasDepth; ++depth)
        {
            if (const auto alias = m_VersionAliasTargets.find(result.Resource.ToView());
                alias != m_VersionAliasTargets.end())
            {
                result.Resource = alias->second;
                continue;
            }
            const auto view = m_TextureViewDefinitions.find(result.Resource.ToView());
            if (view == m_TextureViewDefinitions.end())
                break;
            const auto& definition = view->second;
            if (definition.Kind == TextureViewKind::TextureMultisampleResolve)
            {
                // A resolve is separate storage, never the MSAA source.
                result.Resource = definition.BackingResource;
                continue;
            }
            if (definition.Kind == TextureViewKind::FramebufferColorAttachment)
            {
                result.AttachmentAspect = PhysicalAccess::Aspect::Color;
                result.AttachmentIndex = definition.AttachmentIndex;
            }
            else if (definition.Kind == TextureViewKind::FramebufferDepthAttachment)
            {
                result.AttachmentAspect = PhysicalAccess::Aspect::Depth;
            }
            else
            {
                // Subresource views select ranges in the parent image.
                // Clamp the access to that selection rather than widening
                // a one-mip/layer read to the entire parent.
                const auto mapSpan = [](u32& base, u32& count, u32 parentBase, u32 parentCount)
                {
                    const u64 mappedBase = static_cast<u64>(parentBase) + base;
                    base = static_cast<u32>(std::min(mappedBase, static_cast<u64>(~0u)));
                    if (parentCount != ~0u)
                        count = std::min(count, mappedBase < static_cast<u64>(parentBase) + parentCount
                                                    ? static_cast<u32>(static_cast<u64>(parentBase) + parentCount - mappedBase)
                                                    : 0u);
                };
                mapSpan(result.Range.BaseMip, result.Range.MipCount, definition.ParentRange.BaseMip, definition.ParentRange.MipCount);
                mapSpan(result.Range.BaseLayer, result.Range.LayerCount, definition.ParentRange.BaseLayer, definition.ParentRange.LayerCount);
                mapSpan(result.Range.BaseSlice, result.Range.SliceCount, definition.ParentRange.BaseSlice, definition.ParentRange.SliceCount);
            }
            result.Resource = definition.ParentResource;
        }
        return result;
    }

    TArray64<RenderGraph::Hazard> RenderGraph::ValidateResourceHazardsInternal()
    {
        OLO_PROFILE_FUNCTION();

        // Ensure the registry and topology are up to date before delegating
        // to the pure validator module.
        EnsureResourceRegistryBuilt();

        if (m_DependencyGraphDirty)
        {
            if (!UpdateDependencyGraph())
            {
                // Partial topo order is useless — running the remaining
                // validator over an incomplete m_ExecutionOrder would produce
                // misleading "missing dependency" reports for passes the
                // cycle excluded. Surface a synthetic Cycle hazard so
                // callers can distinguish "no hazards" from "could not
                // validate" (the empty-vector overload used to conflate
                // both).
                OLO_CORE_ERROR("RenderGraph::ValidateResourceHazards: aborting (graph has a cycle)");
                TArray64<Hazard> hazards;
                Hazard h;
                h.Kind = HazardKind::Cycle;
                h.Message = "RenderGraph contains a cycle; resource hazard validation aborted";
                hazards.Add(std::move(h));
                return hazards;
            }
            // Note: we deliberately leave m_DependencyGraphDirty set so the
            // first Execute() after validation still runs ResolveFinalPass +
            // submission-plan rebuild. The validator only needs topo order.
        }

        // Delegate to the extracted hazard-validator module.
        auto hazards = RenderGraphHazardValidator::Validate({
            .IsPassReachable = [this](std::string_view passName)
            { return IsPassReachable(passName); },
            .ResolveTexture = [this](RGTextureHandle handle)
            { return ResolveTexture(handle); },
            .HasBufferBacking = [this](RGBufferHandle handle)
            {
                if (ResolveBuffer(handle) != 0u)
                    return true;
                const auto identity = ResolveBufferHandle(handle);
                const auto& registry = RHI::ResourceRegistry::Get();
                return registry.IsLive(identity) && registry.KindOf(identity) == RHI::ResourceKind::Buffer; },
            .ResolveFramebuffer = [this](RGFramebufferHandle handle)
            { return ResolveFramebuffer(handle); },
            .ResolvePhysicalAccess = [this](std::string_view name, const RGSubresourceRange& range)
            { return ResolvePhysicalAccessForValidation(name, range); },
            .ExecutionOrder = { m_ExecutionOrder.GetData(), static_cast<sizet>(m_ExecutionOrder.Num()) },
            .Dependencies = m_Dependencies,
            .PassAccessDeclarations = m_PassAccessDeclarations,
            .PassFeedbackDeclarations = m_PassFeedbackDeclarations,
            .PassSetupAccessDeclarations = &m_PassSetupAccessDeclarations,
            .RegistryDiagnostics = { m_ResourceRegistryDiagnostics.GetData(), static_cast<sizet>(m_ResourceRegistryDiagnostics.Num()) },
            .RegisteredResources = { m_RegisteredResources.GetData(), static_cast<sizet>(m_RegisteredResources.Num()) },
        });
        // Out-of-band declarations (#1331) are validated against the same
        // order, from their own map: no physical planner sees them.
        AppendOutOfBandDeclarationHazards(hazards);
        return hazards;
    }

    void RenderGraph::EnsureResourceRegistryBuilt() const
    {
        if (!m_ResourceRegistryDirty)
            return;

        auto isTextureKind = [](const RGResourceHandle::Kind kind)
        {
            return kind == RGResourceHandle::Kind::Texture2D ||
                   kind == RGResourceHandle::Kind::Texture2DArray ||
                   kind == RGResourceHandle::Kind::Texture3D ||
                   kind == RGResourceHandle::Kind::TextureCube ||
                   kind == RGResourceHandle::Kind::TextureCubeArray;
        };

        auto isBufferKind = [](const RGResourceHandle::Kind kind)
        {
            return kind == RGResourceHandle::Kind::UniformBuffer ||
                   kind == RGResourceHandle::Kind::StorageBuffer;
        };

        // Pure registry build (descriptor merging + access walking +
        // kind-mismatch diagnostics + canonical sort). Delegated to the
        // RenderGraphResourceRegistry module.
        auto built = RenderGraphResourceRegistry::Build({
            .ImportedResources = m_ImportedResources,
            .TransientResourceDescs = m_TransientResourceDescs,
            .TextureViewResourceDescs = m_TextureViewResourceDescs,
            .InsertionOrder = { m_InsertionOrder.GetData(), static_cast<sizet>(m_InsertionOrder.Num()) },
            .PassAccessDeclarations = m_PassAccessDeclarations,
            .IsExternallyBackedTransientResource = [this](std::string_view name)
            { return IsExternallyBackedTransientResource(name); },
        });

        m_ResourceRegistry = std::move(built.Registry);
        m_RegisteredResources = std::move(built.Sorted);
        m_ResourceRegistryDiagnostics = std::move(built.Diagnostics);

        // Reconcile per-type handle slot tables + allocate handles
        // for live resources. The generic slot-allocator pattern is shared
        // across the three handle families and lives in the
        // RenderGraphHandleAllocator module.
        RGTransparentStringSet activeTextureNames;
        RGTransparentStringSet activeBufferNames;
        RGTransparentStringSet activeFramebufferNames;
        for (const auto& info : m_RegisteredResources)
        {
            if (isTextureKind(info.Desc.Kind))
                activeTextureNames.insert(info.Name.ToStdString());
            else if (isBufferKind(info.Desc.Kind))
                activeBufferNames.insert(info.Name.ToStdString());
            else if (info.Desc.Kind == RGResourceHandle::Kind::Framebuffer)
                activeFramebufferNames.insert(info.Name.ToStdString());
            else
            {
                // No additional handling required.
            }
        }

        RenderGraphHandleAllocator::Reconcile(m_TextureHandlesByName, m_TextureHandleSlots, m_FreeTextureHandleIndices, activeTextureNames);
        RenderGraphHandleAllocator::Reconcile(m_BufferHandlesByName, m_BufferHandleSlots, m_FreeBufferHandleIndices, activeBufferNames);
        RenderGraphHandleAllocator::Reconcile(m_FramebufferHandlesByName, m_FramebufferHandleSlots, m_FreeFramebufferHandleIndices, activeFramebufferNames);

        for (auto& info : m_RegisteredResources)
        {
            if (isTextureKind(info.Desc.Kind))
            {
                info.TextureHandle = RenderGraphHandleAllocator::Allocate(info.Name.ToStdString(),
                                                                          m_TextureHandlesByName,
                                                                          m_TextureHandleSlots,
                                                                          m_PhysicalTextures,
                                                                          m_FreeTextureHandleIndices,
                                                                          [](u32 index, u32 generation)
                                                                          {
                                                                              return RGTextureHandle{ index, generation };
                                                                          });
            }
            else if (isBufferKind(info.Desc.Kind))
            {
                info.BufferHandle = RenderGraphHandleAllocator::Allocate(info.Name.ToStdString(),
                                                                         m_BufferHandlesByName,
                                                                         m_BufferHandleSlots,
                                                                         m_PhysicalBuffers,
                                                                         m_FreeBufferHandleIndices,
                                                                         [](u32 index, u32 generation)
                                                                         {
                                                                             return RGBufferHandle{ index, generation };
                                                                         });
            }
            else if (info.Desc.Kind == RGResourceHandle::Kind::Framebuffer)
            {
                info.FramebufferHandle = RenderGraphHandleAllocator::Allocate(info.Name.ToStdString(),
                                                                              m_FramebufferHandlesByName,
                                                                              m_FramebufferHandleSlots,
                                                                              m_PhysicalFramebuffers,
                                                                              m_FreeFramebufferHandleIndices,
                                                                              [](u32 index, u32 generation)
                                                                              {
                                                                                  return RGFramebufferHandle{ index, generation };
                                                                              });
            }
            else
            {
                // No additional handling required.
            }
        }

        m_ResourceRegistryDirty = false;
    }

    FString RenderGraph::BuildTransientAliasGroup(const RGResourceDesc& desc)
    {
        return RenderGraphTransientPlanner::BuildAliasGroup(desc);
    }

    u64 RenderGraph::EstimateTransientBytes(const RGResourceDesc& desc)
    {
        return RenderGraphTransientPlanner::EstimateBytes(desc);
    }

    bool RenderGraph::IsTransientDescriptorAllocatable(const RGResourceDesc& desc)
    {
        return RenderGraphTransientPlanner::IsAllocatable(desc);
    }

    std::string_view RenderGraph::GetTransientDescriptorSkipReason(const RGResourceDesc& desc)
    {
        return RenderGraphTransientPlanner::GetSkipReason(desc);
    }

    void RenderGraph::RebuildTransientPlan()
    {
        // Delegate the lifetime scan + alias-slot assignment to the
        // RenderGraphTransientPlanner module.
        m_TransientPlan = RenderGraphTransientPlanner::ComputePlan({
            .TransientResourceDescs = m_TransientResourceDescs,
            .ExecutionOrder = { m_ExecutionOrder.GetData(), static_cast<sizet>(m_ExecutionOrder.Num()) },
            .PassAccessDeclarations = m_PassAccessDeclarations,
            .PassLifetimeExtensions = m_PassLifetimeExtensions,
            .VersionAliasTargets = m_VersionAliasTargets,
            .IsPassReachable = [this](std::string_view passName)
            { return IsPassReachable(passName); },
            .IsExternallyBackedTransientResource = [this](std::string_view name)
            { return IsExternallyBackedTransientResource(name); },
            .IsExtractedAfterExecution = [this](std::string_view name)
            { return IsExtractedAfterExecution(name); },
        });
    }

    bool RenderGraph::DumpToDot(const std::string& filePath) const
    {
        OLO_PROFILE_FUNCTION();

        std::ofstream out(filePath);
        if (!out.is_open())
        {
            OLO_CORE_ERROR("RenderGraph::DumpToDot: failed to open '{}' for writing", filePath);
            return false;
        }

        const auto queueLaneToString = [](const QueueLane lane) -> const char*
        {
            switch (lane)
            {
                case QueueLane::Compute:
                    return "Compute";
                case QueueLane::Copy:
                    return "Copy";
                case QueueLane::Graphics:
                default:
                    return "Graphics";
            }
        };

        out << "// OloEngine RenderGraph — generated by RenderGraph::DumpToDot\n";
        out << "// Render with:  dot -Tsvg " << filePath << " -o graph.svg\n";
        out << "// Node colours: blue=Graphics, amber=Compute, teal=Copy, green=FinalPass, grey=Culled\n";
        out << "digraph RenderGraph {\n";
        out << "    rankdir=LR;\n";
        out << "    node [shape=box, style=\"rounded,filled\", fillcolor=\"#e8f0fe\", fontname=\"Helvetica\"];\n";
        out << "    edge [fontname=\"Helvetica\", fontsize=10];\n\n";

        // Nodes in insertion order; final pass is double-ringed.
        // Compute passes are amber (#fff3cd), copy passes are teal (#cff4fc),
        //                   async-compute candidates get a "[async]" label prefix.
        for (const auto& name : m_InsertionOrder)
        {
            const bool isFinal = (name == m_FinalPassName);

            const auto workType = GetGraphEntryWorkType(name.ToView());
            const bool isCompute = workType == RenderGraphPassWorkType::Compute;
            const bool isCopy = workType == RenderGraphPassWorkType::Copy;
            const bool isAsyncCandidate = IsGraphEntryAsyncComputeCandidate(name.ToView());

            const std::string label = isAsyncCandidate ? ("[async] " + name.ToStdString()) : name.ToStdString();

            out << "    \"" << name.ToView() << "\"";

            std::vector<std::string> attributes;
            attributes.push_back(std::string("label=\"") + label + "\"");
            if (isFinal)
                attributes.emplace_back("peripheries=2");

            const bool hasReachabilityData = !m_ReachablePasses.empty();
            if (const bool isCulled = hasReachabilityData && !m_ReachablePasses.contains(name); isCulled)
            {
                attributes.emplace_back("fillcolor=\"#f2f2f2\"");
                attributes.emplace_back("style=\"rounded,dashed,filled\"");
            }
            else if (isFinal)
            {
                attributes.emplace_back("fillcolor=\"#d4edda\"");
            }
            else if (isCompute)
            {
                // Amber: compute-dispatch only — no rasterization
                attributes.emplace_back("fillcolor=\"#fff3cd\"");
            }
            else if (isCopy)
            {
                // Teal: transfer/blit only
                attributes.emplace_back("fillcolor=\"#cff4fc\"");
            }
            else
            {
                // No additional handling required.
            }

            if (!attributes.empty())
            {
                out << " [";
                for (sizet i = 0; i < attributes.size(); ++i)
                {
                    out << attributes[i];
                    if (i + 1 < attributes.size())
                        out << ", ";
                }
                out << "]";
            }

            out << ";\n";
        }
        out << "\n";

        // Dashed grey edges = ordering-only (AddExecutionDependency / ConnectPass)
        for (const auto& [consumer, producers] : m_Dependencies)
        {
            for (const auto& producer : producers)
            {
                out << "    \"" << producer.ToView() << "\" -> \"" << consumer
                    << "\" [style=dashed, color=\"#5f6368\", label=\"order\"];\n";
            }
        }

        out << "\n    // Planned barriers\n";
        for (const auto& barrier : m_PlannedBarriers)
        {
            out << "    // before '" << barrier.BeforePass.ToView() << "': resource='" << barrier.Resource.ToView()
                << "', flags=0x" << std::hex << std::to_underlying(barrier.Flags) << std::dec << "\n";
        }

        out << "\n    // Barrier diagnostics\n";
        for (const auto& diagnostic : m_BarrierDiagnostics)
        {
            out << "    // pass='" << diagnostic.PassName.ToView() << "', resource='" << diagnostic.Resource.ToView()
                << "': " << diagnostic.Message.ToView() << "\n";
        }

        out << "\n    // Async batch lane assignments\n";
        const auto batches = GetAsyncComputeBatches();
        for (sizet i = 0; i < batches.Num(); ++i)
        {
            out << "    // batch " << i << ": lane=" << queueLaneToString(batches[i].Lane) << ", passes=[";
            for (sizet pi = 0; pi < batches[i].ComputeNodes.Num(); ++pi)
            {
                out << batches[i].ComputeNodes[pi].ToView();
                if (pi + 1 < batches[i].ComputeNodes.Num())
                    out << ",";
            }
            out << "]\n";
        }

        // Cross-lane sync records in DOT comments.
        const auto dotTransitions = GetResourceTransitions();
        const auto crossLaneDot = std::ranges::count_if(dotTransitions,
                                                        [](const ResourceTransition& tr)
                                                        { return tr.IsCrossLane; });
        out << "\n    // Cross-lane sync records (" << crossLaneDot << " total)\n";
        for (const auto& tr : dotTransitions)
        {
            if (!tr.IsCrossLane)
                continue;
            out << "    // cross-lane: resource='" << tr.ResourceName.ToView()
                << "', producer='" << tr.ProducerPass.ToView() << "' (" << queueLaneToString(tr.ProducerLane) << ")"
                << " -> consumer='" << tr.ConsumerPass.ToView() << "' (" << queueLaneToString(tr.ConsumerLane) << ")\n";
        }

        out << "}\n";
        out.close();

        OLO_CORE_INFO("RenderGraph::DumpToDot: wrote {} passes, {} dependency groups to '{}'",
                      m_InsertionOrder.Num(),
                      m_Dependencies.size(),
                      filePath);
        return true;
    }

    bool RenderGraph::DumpToJson(const std::string& filePath) const
    {
        OLO_PROFILE_FUNCTION();

        EnsureResourceRegistryBuilt();

        std::ofstream out(filePath);
        if (!out.is_open())
        {
            OLO_CORE_ERROR("RenderGraph::DumpToJson: failed to open '{}' for writing", filePath);
            return false;
        }

        const auto jsonEscape = [](std::string_view value)
        {
            std::string escaped;
            escaped.reserve(value.size());
            for (const char c : value)
            {
                switch (c)
                {
                    case '\\':
                        escaped += "\\\\";
                        break;
                    case '"':
                        escaped += "\\\"";
                        break;
                    case '\n':
                        escaped += "\\n";
                        break;
                    case '\r':
                        escaped += "\\r";
                        break;
                    case '\t':
                        escaped += "\\t";
                        break;
                    default:
                        escaped.push_back(c);
                        break;
                }
            }
            return escaped;
        };

        const auto barrierDiagnosticKindToString = [](const BarrierDiagnosticKind kind)
        {
            switch (kind)
            {
                case BarrierDiagnosticKind::MissingProducer:
                    return "MissingProducer";
                case BarrierDiagnosticKind::CulledProducer:
                    return "CulledProducer";
                case BarrierDiagnosticKind::UnmappedTransition:
                    return "UnmappedTransition";
                case BarrierDiagnosticKind::StaleExtractionHandle:
                    return "StaleExtractionHandle";
                case BarrierDiagnosticKind::ExtractionOfCulledResource:
                    return "ExtractionOfCulledResource";
                case BarrierDiagnosticKind::InvalidHistoryContract:
                    return "InvalidHistoryContract";
                default:
                    return "Unknown";
            }
        };

        // Work-type string conversion for JSON/DOT output.
        const auto passWorkTypeToString = [](const RenderGraphPassWorkType type) -> const char*
        {
            switch (type)
            {
                case RenderGraphPassWorkType::Compute:
                    return "Compute";
                case RenderGraphPassWorkType::Copy:
                    return "Copy";
                case RenderGraphPassWorkType::Graphics:
                default:
                    return "Graphics";
            }
        };

        const auto queueLaneToString = [](const QueueLane lane) -> const char*
        {
            switch (lane)
            {
                case QueueLane::Compute:
                    return "Compute";
                case QueueLane::Copy:
                    return "Copy";
                case QueueLane::Graphics:
                default:
                    return "Graphics";
            }
        };

        const auto readUsageToString = [](const RGReadUsage usage)
        {
            switch (usage)
            {
                case RGReadUsage::ShaderSample:
                    return "ShaderSample";
                case RGReadUsage::ShaderImage:
                    return "ShaderImage";
                case RGReadUsage::ShaderStorage:
                    return "ShaderStorage";
                case RGReadUsage::RenderTargetRead:
                    return "RenderTargetRead";
                case RGReadUsage::ComputeIndirectArgs:
                    return "ComputeIndirectArgs";
                case RGReadUsage::TransferSource:
                    return "TransferSource";
                case RGReadUsage::InputAttachment:
                    return "InputAttachment";
                default:
                    return "Unknown";
            }
        };

        const auto writeUsageToString = [](const RGWriteUsage usage)
        {
            switch (usage)
            {
                case RGWriteUsage::RenderTarget:
                    return "RenderTarget";
                case RGWriteUsage::DepthStencil:
                    return "DepthStencil";
                case RGWriteUsage::ShaderImage:
                    return "ShaderImage";
                case RGWriteUsage::ShaderStorage:
                    return "ShaderStorage";
                case RGWriteUsage::TransferDest:
                    return "TransferDest";
                case RGWriteUsage::Clear:
                    return "Clear";
                default:
                    return "Unknown";
            }
        };

        // Transitions carry the unified RHI::Access pair
        // (ADR 0011 §1.5) instead of the read/write usage split above.
        const auto accessToString = [](const RHI::Access access)
        {
            switch (access)
            {
                case RHI::Access::Undefined:
                    return "Undefined";
                case RHI::Access::IndirectArgsRead:
                    return "IndirectArgsRead";
                case RHI::Access::IndexRead:
                    return "IndexRead";
                case RHI::Access::VertexAttributeRead:
                    return "VertexAttributeRead";
                case RHI::Access::UniformRead:
                    return "UniformRead";
                case RHI::Access::ShaderSampleRead:
                    return "ShaderSampleRead";
                case RHI::Access::StorageRead:
                    return "StorageRead";
                case RHI::Access::StorageWrite:
                    return "StorageWrite";
                case RHI::Access::StorageReadWrite:
                    return "StorageReadWrite";
                case RHI::Access::ColorAttachmentRead:
                    return "ColorAttachmentRead";
                case RHI::Access::ColorAttachmentWrite:
                    return "ColorAttachmentWrite";
                case RHI::Access::DepthStencilAttachmentRead:
                    return "DepthStencilAttachmentRead";
                case RHI::Access::DepthStencilAttachmentWrite:
                    return "DepthStencilAttachmentWrite";
                case RHI::Access::InputAttachmentRead:
                    return "InputAttachmentRead";
                case RHI::Access::TransferRead:
                    return "TransferRead";
                case RHI::Access::TransferWrite:
                    return "TransferWrite";
                case RHI::Access::ClearAsLoadOp:
                    return "ClearAsLoadOp";
                case RHI::Access::ClearAsTransfer:
                    return "ClearAsTransfer";
                case RHI::Access::Present:
                    return "Present";
            }

            return "Unknown";
        };

        // Helper to serialise RGSubresourceRange as a compact
        // JSON object.  ~0u (= all mips/layers/slices) is written as -1 so that
        // consumers can distinguish "full range" from an explicit 1-element range.
        const auto subresourceRangeToJson = [](const RGSubresourceRange& r) -> std::string
        {
            auto enc = [](u32 v) -> std::string
            {
                return (v == ~0u) ? "-1" : std::to_string(v);
            };
            return "{ \"baseMip\": " + enc(r.BaseMip) +
                   ", \"mipCount\": " + enc(r.MipCount) +
                   ", \"baseLayer\": " + enc(r.BaseLayer) +
                   ", \"layerCount\": " + enc(r.LayerCount) +
                   ", \"baseSlice\": " + enc(r.BaseSlice) +
                   ", \"sliceCount\": " + enc(r.SliceCount) + " }";
        };

        struct LifetimeInfo
        {
            u32 FirstIndex = std::numeric_limits<u32>::max();
            u32 LastIndex = 0;
            std::string FirstPass;
            std::string LastPass;
            u32 ReadCount = 0;
            u32 WriteCount = 0;
        };

        RGTransparentStringMap<LifetimeInfo> lifetimeByResource;
        RGTransparentStringMap<RGTransparentStringSet> readModesByResource;
        RGTransparentStringMap<RGTransparentStringSet> writeModesByResource;

        auto noteLifetimeAccess = [&lifetimeByResource](std::string_view resource,
                                                        const bool isWrite,
                                                        std::string_view passName,
                                                        const u32 passIndex)
        {
            if (resource.empty())
                return;

            auto& info = lifetimeByResource[std::string(resource)];
            if (passIndex < info.FirstIndex)
            {
                info.FirstIndex = passIndex;
                info.FirstPass = passName;
            }
            if (passIndex >= info.LastIndex)
            {
                info.LastIndex = passIndex;
                info.LastPass = passName;
            }

            if (isWrite)
                ++info.WriteCount;
            else
                ++info.ReadCount;
        };

        for (u32 passIndex = 0; passIndex < static_cast<u32>(m_ExecutionOrder.Num()); ++passIndex)
        {
            const auto& passName = m_ExecutionOrder[passIndex];

            if (const auto* accesses = FindPassAccessDeclarations(m_PassAccessDeclarations, passName.ToView()))
            {
                for (const auto& access : *accesses)
                {
                    noteLifetimeAccess(access.ResourceName.ToView(), access.IsWrite, passName.ToView(), passIndex);
                    if (access.IsWrite)
                        writeModesByResource[access.ResourceName.ToStdString()].insert(writeUsageToString(access.WriteUsage));
                    else
                        readModesByResource[access.ResourceName.ToStdString()].insert(readUsageToString(access.ReadUsage));
                }
            }
        }

        f64 totalCpuMs = 0.0;
        f64 maxCpuMs = 0.0;
        std::string maxPassName;
        RGTransparentStringMap<f64> cpuMsByPass;
        cpuMsByPass.reserve(m_LastExecutionTimings.Num());
        for (const auto& timing : m_LastExecutionTimings)
        {
            totalCpuMs += timing.CpuMs;
            cpuMsByPass[timing.NodeName.ToStdString()] = timing.CpuMs;
            if (timing.CpuMs > maxCpuMs)
            {
                maxCpuMs = timing.CpuMs;
                maxPassName = timing.NodeName.ToStdString();
            }
        }
        const RGTransparentStringSet culledPasses(m_CulledPasses.begin(), m_CulledPasses.end());

        RGTransparentStringMap<u32> passOrderIndexByName;
        passOrderIndexByName.reserve(m_ExecutionOrder.Num());
        for (sizet i = 0; i < m_ExecutionOrder.Num(); ++i)
            passOrderIndexByName[m_ExecutionOrder[i].ToStdString()] = static_cast<u32>(i);

        std::vector<std::string> timingDigestEntries;
        timingDigestEntries.reserve(m_ExecutionOrder.Num());
        std::string timingDigestConcat;

        std::vector<std::string> resourceDigestEntries;
        std::string resourceDigestConcat;
        u32 resourceDigestAccessCount = 0;

        std::vector<std::string> barrierDigestEntries;
        std::string barrierDigestConcat;
        u32 barrierFlagsOr = 0;
        u32 missingProducerCount = 0;
        u32 culledProducerCount = 0;
        u32 unmappedTransitionCount = 0;
        u32 staleExtractionCount = 0;
        u32 extractionOfCulledCount = 0;

        const auto executedPassCount = m_LastExecutionTimings.Num();
        const auto averageCpuMs = executedPassCount > 0
                                      ? (totalCpuMs / static_cast<f64>(executedPassCount))
                                      : 0.0;

        for (sizet i = 0; i < m_ExecutionOrder.Num(); ++i)
        {
            const auto& passName = m_ExecutionOrder[i];
            const auto timingIt = cpuMsByPass.find(passName);
            const auto executed = timingIt != cpuMsByPass.end();
            const auto cpuMs = executed ? timingIt->second : 0.0;
            const auto cpuUs = static_cast<i64>((cpuMs * 1000.0) + 0.5);

            std::string entry = std::string(passName) + "@" + std::to_string(i) + "=" + std::to_string(cpuUs);
            if (!timingDigestConcat.empty())
                timingDigestConcat += "|";
            timingDigestConcat += entry;
            timingDigestEntries.push_back(std::move(entry));
        }

        {
            std::vector<std::string> descriptorEntries;
            descriptorEntries.reserve(m_RegisteredResources.Num());
            for (const auto& resource : m_RegisteredResources)
            {
                descriptorEntries.push_back(std::string("res:") + resource.Name.ToStdString() + ":" + std::string(ToString(resource.Desc.Kind)) +
                                            ":" + (resource.Desc.Imported ? "1" : "0") +
                                            ":xb" + (resource.HasExternalBacking ? "1" : "0"));
            }
            std::ranges::sort(descriptorEntries);
            resourceDigestEntries.insert(resourceDigestEntries.end(), descriptorEntries.begin(), descriptorEntries.end());

            std::vector<std::string> lifetimeNames;
            lifetimeNames.reserve(lifetimeByResource.size());
            for (const auto& [resource, info] : lifetimeByResource)
                lifetimeNames.push_back(resource);
            std::ranges::sort(lifetimeNames);
            for (const auto& resource : lifetimeNames)
            {
                const auto& info = lifetimeByResource.at(resource);
                resourceDigestEntries.push_back(std::string("life:") + resource + "@" + std::to_string(info.FirstIndex) +
                                                "-" + std::to_string(info.LastIndex) + ":r" +
                                                std::to_string(info.ReadCount) + ":w" +
                                                std::to_string(info.WriteCount));
            }

            RGTransparentStringSet accessResourcesSet;
            for (const auto& [resource, modes] : readModesByResource)
                accessResourcesSet.insert(resource);
            for (const auto& [resource, modes] : writeModesByResource)
                accessResourcesSet.insert(resource);

            std::vector<std::string> accessResources;
            accessResources.reserve(accessResourcesSet.size());
            for (const auto& resource : accessResourcesSet)
                accessResources.push_back(resource);
            std::ranges::sort(accessResources);
            resourceDigestAccessCount = static_cast<u32>(accessResources.size());

            for (const auto& resource : accessResources)
            {
                std::vector<std::string> readModes;
                if (const auto readsIt = readModesByResource.find(resource); readsIt != readModesByResource.end())
                {
                    readModes.assign(readsIt->second.begin(), readsIt->second.end());
                    std::ranges::sort(readModes);
                }

                std::vector<std::string> writeModes;
                if (const auto writesIt = writeModesByResource.find(resource); writesIt != writeModesByResource.end())
                {
                    writeModes.assign(writesIt->second.begin(), writesIt->second.end());
                    std::ranges::sort(writeModes);
                }

                std::string accessEntry = std::string("acc:") + resource + ":r[";
                for (sizet i = 0; i < readModes.size(); ++i)
                {
                    accessEntry += readModes[i];
                    if (i + 1 < readModes.size())
                        accessEntry += ",";
                }
                accessEntry += "]:w[";
                for (sizet i = 0; i < writeModes.size(); ++i)
                {
                    accessEntry += writeModes[i];
                    if (i + 1 < writeModes.size())
                        accessEntry += ",";
                }
                accessEntry += "]";
                resourceDigestEntries.push_back(std::move(accessEntry));
            }

            for (const auto& plan : m_TransientPlan)
            {
                resourceDigestEntries.push_back(std::string("alias:") + plan.Resource.ToStdString() + ":" + plan.AliasGroup.ToStdString() +
                                                ":slot=" +
                                                (plan.AliasSlot == std::numeric_limits<u32>::max()
                                                     ? std::string("-1")
                                                     : std::to_string(plan.AliasSlot)) +
                                                ":reachable=" + (plan.Reachable ? "1" : "0") +
                                                ":alloc=" + (plan.WillAllocate ? "1" : "0") +
                                                ":skip=" + plan.SkipReason.ToStdString());
            }

            for (const auto& entry : resourceDigestEntries)
            {
                if (!resourceDigestConcat.empty())
                    resourceDigestConcat += "|";
                resourceDigestConcat += entry;
            }
        }

        {
            struct BarrierDigestRow
            {
                std::string BeforePass;
                std::string Resource;
                u32 Flags = 0;
            };

            std::vector<BarrierDigestRow> barrierRows;
            barrierRows.reserve(m_PlannedBarriers.Num());
            for (const auto& barrier : m_PlannedBarriers)
            {
                const auto flags = std::to_underlying(barrier.Flags);
                barrierRows.push_back({ barrier.BeforePass.ToStdString(), barrier.Resource.ToStdString(), flags });
                barrierFlagsOr |= flags;
            }
            std::ranges::sort(barrierRows,
                              [](const BarrierDigestRow& lhs, const BarrierDigestRow& rhs)
                              {
                                  if (lhs.BeforePass != rhs.BeforePass)
                                      return lhs.BeforePass < rhs.BeforePass;
                                  if (lhs.Resource != rhs.Resource)
                                      return lhs.Resource < rhs.Resource;
                                  return lhs.Flags < rhs.Flags;
                              });

            barrierDigestEntries.reserve(m_PlannedBarriers.Num() + m_BarrierDiagnostics.Num());
            for (const auto& row : barrierRows)
            {
                barrierDigestEntries.push_back(std::string("bar:") + row.BeforePass + "/" + row.Resource +
                                               "/" + std::to_string(row.Flags));
            }

            struct DiagnosticDigestRow
            {
                std::string Kind;
                std::string Pass;
                std::string Resource;
            };

            std::vector<DiagnosticDigestRow> diagnosticRows;
            diagnosticRows.reserve(m_BarrierDiagnostics.Num());
            for (const auto& diagnostic : m_BarrierDiagnostics)
            {
                const auto kind = std::string(barrierDiagnosticKindToString(diagnostic.Kind));
                diagnosticRows.push_back({ kind, diagnostic.PassName.ToStdString(), diagnostic.Resource.ToStdString() });
                switch (diagnostic.Kind)
                {
                    case BarrierDiagnosticKind::MissingProducer:
                        ++missingProducerCount;
                        break;
                    case BarrierDiagnosticKind::CulledProducer:
                        ++culledProducerCount;
                        break;
                    case BarrierDiagnosticKind::UnmappedTransition:
                        ++unmappedTransitionCount;
                        break;
                    case BarrierDiagnosticKind::StaleExtractionHandle:
                        ++staleExtractionCount;
                        break;
                    case BarrierDiagnosticKind::ExtractionOfCulledResource:
                        ++extractionOfCulledCount;
                        break;
                    case BarrierDiagnosticKind::InvalidHistoryContract:
                        break;
                    default:
                        break;
                }
            }
            std::ranges::sort(diagnosticRows,
                              [](const DiagnosticDigestRow& lhs, const DiagnosticDigestRow& rhs)
                              {
                                  if (lhs.Kind != rhs.Kind)
                                      return lhs.Kind < rhs.Kind;
                                  if (lhs.Pass != rhs.Pass)
                                      return lhs.Pass < rhs.Pass;
                                  return lhs.Resource < rhs.Resource;
                              });
            for (const auto& row : diagnosticRows)
            {
                barrierDigestEntries.push_back(std::string("diag:") + row.Kind + "/" + row.Pass + "/" + row.Resource);
            }

            for (const auto& entry : barrierDigestEntries)
            {
                if (!barrierDigestConcat.empty())
                    barrierDigestConcat += "|";
                barrierDigestConcat += entry;
            }
        }

        // Count compute/async-compute passes for frameSummary + graphDigest.
        u32 computePassCount = 0;
        u32 asyncComputeCandidateCount = 0;
        u32 historyResourceCount = 0;
        const auto externalTextureSinkContractCount = static_cast<u32>(m_ExternalTextureSinkContracts.Num());
        const auto externallyBackedTransientRootCount =
            static_cast<u32>(m_ExternallyBackedTransientTextures.size() + m_ExternallyBackedTransientFramebuffers.size());
        u32 externallyBackedResourceCount = 0;
        struct PassAuthoringRow
        {
            std::string PassName;
            bool Reachable = false;
        };

        std::vector<PassAuthoringRow> passAuthoringRows;
        passAuthoringRows.reserve(m_InsertionOrder.Num());
        for (const auto& passName : m_ExecutionOrder)
        {
            if (GetGraphEntryWorkType(passName.ToView()) == RenderGraphPassWorkType::Compute)
                ++computePassCount;
            if (IsGraphEntryAsyncComputeCandidate(passName.ToView()))
                ++asyncComputeCandidateCount;
        }
        for (const auto& resource : m_RegisteredResources)
        {
            if (IsHistoryTextureResource(resource.Name.ToView()))
                ++historyResourceCount;
            if (resource.HasExternalBacking)
                ++externallyBackedResourceCount;
        }

        for (const auto& passName : m_InsertionOrder)
        {
            if (const auto node = TryGetGraphEntryNode(passName.ToView(), m_NodeLookup); !node)
                continue;

            passAuthoringRows.push_back(PassAuthoringRow{
                .PassName = passName.ToStdString(),
                .Reachable = m_ReachablePasses.contains(passName),
            });
        }

        // Batch resource dependency counts for frameSummary/graphDigest.
        const auto dumpBatches = GetAsyncComputeBatches();
        const auto submissionPlan = GetSubmissionPlan();
        u32 batchInputResourceCount = 0;
        u32 batchOutputResourceCount = 0;
        for (const auto& batch : dumpBatches)
        {
            batchInputResourceCount += static_cast<u32>(batch.InputResources.Num());
            batchOutputResourceCount += static_cast<u32>(batch.OutputResources.Num());
        }

        // Resource transition records for frameSummary/graphDigest.
        const auto dumpTransitions = GetResourceTransitions();
        const auto resourceTransitionCount = static_cast<u32>(dumpTransitions.Num());
        // Count cross-lane sync transitions.
        const auto crossLaneSyncCount = static_cast<u32>(std::ranges::count_if(
            dumpTransitions,
            [](const ResourceTransition& tr)
            { return tr.IsCrossLane; }));
        u32 fenceEdgeCount = 0;
        for (const auto& command : submissionPlan)
        {
            if (command.CommandKind == SubmissionCommand::Kind::FenceSignal)
                fenceEdgeCount += static_cast<u32>(command.FenceEdges.Num());
        }

        // Unified resource lifetime records.
        const auto dumpLifetimes = GetResourceLifetimes();
        const auto resourceLifetimeCount = static_cast<u32>(dumpLifetimes.Num());
        u32 resolveFailureCount = 0;
        for (const auto& failure : m_ResolveFailures)
            resolveFailureCount += failure.Count;

        const auto submissionCommandKindToString = [](const SubmissionCommand::Kind kind)
        {
            switch (kind)
            {
                case SubmissionCommand::Kind::Pass:
                    return "Pass";
                case SubmissionCommand::Kind::MemoryBarrier:
                    return "MemoryBarrier";
                case SubmissionCommand::Kind::BatchBegin:
                    return "BatchBegin";
                case SubmissionCommand::Kind::BatchEnd:
                    return "BatchEnd";
                case SubmissionCommand::Kind::FenceWait:
                    return "FenceWait";
                case SubmissionCommand::Kind::FenceSignal:
                    return "FenceSignal";
                default:
                    return "Unknown";
            }
        };

        out << "{\n";
        // 18: the out-of-band schedule section (#1331).
        out << "  \"schemaVersion\": 18,\n";
        out << "  \"timingVersion\": 4,\n";
        out << "  \"finalPass\": \"" << jsonEscape(m_FinalPassName.ToView()) << "\",\n";
        out << "  \"hasExplicitFinalPass\": " << (m_HasExplicitFinalPass ? "true" : "false") << ",\n";
        out << "  \"hasTimings\": " << (m_LastExecutionTimings.IsEmpty() ? "false" : "true") << ",\n";
        out << "  \"frameSummary\": { "
            << "\"passCount\": " << m_ExecutionOrder.Num()
            << ", \"resourceCount\": " << m_RegisteredResources.Num()
            << ", \"culledPassCount\": " << m_CulledPasses.Num()
            << ", \"plannedBarrierCount\": " << m_PlannedBarriers.Num()
            << ", \"buildDiagnosticCount\": " << m_BuildDiagnostics.Num()
            << ", \"barrierDiagnosticCount\": " << m_BarrierDiagnostics.Num()
            << ", \"transientAliasCount\": " << m_TransientPlan.Num()
            << ", \"timingsCount\": " << executedPassCount
            << ", \"computePassCount\": " << computePassCount
            << ", \"asyncComputeCandidateCount\": " << asyncComputeCandidateCount
            << ", \"historyResourceCount\": " << historyResourceCount
            << ", \"externallyBackedTransientRootCount\": " << externallyBackedTransientRootCount
            << ", \"externallyBackedResourceCount\": " << externallyBackedResourceCount
            << ", \"temporalHistoryContractCount\": " << m_TemporalHistoryContracts.Num()
            << ", \"externalTextureSinkContractCount\": " << externalTextureSinkContractCount
            << ", \"asyncBatchCount\": " << dumpBatches.Num()
            << ", \"batchInputResourceCount\": " << batchInputResourceCount
            << ", \"batchOutputResourceCount\": " << batchOutputResourceCount
            << ", \"submissionCommandCount\": " << submissionPlan.Num()
            << ", \"fenceEdgeCount\": " << fenceEdgeCount
            << ", \"resourceTransitionCount\": " << resourceTransitionCount
            << ", \"crossLaneSyncCount\": " << crossLaneSyncCount
            << ", \"resourceLifetimeCount\": " << resourceLifetimeCount
            << ", \"resolveFailureCount\": " << resolveFailureCount
            // Load-bearing cache key (#530): external per-frame caches (the
            // blackboard-populate fingerprint) hash this so a reconfigure that
            // wipes the blackboard forces a repopulate. Emit it so a
            // reads=0/writes=0 cull can be traced to a stale cache from the dump
            // alone.
            << ", \"topologyGeneration\": " << m_TopologyGeneration
            << " },\n";
        out << "  \"buildStats\": { "
            << "\"passesVisited\": " << m_LastBuildStats.PassesVisited
            << ", \"declaredReads\": " << m_LastBuildStats.DeclaredReads
            << ", \"declaredWrites\": " << m_LastBuildStats.DeclaredWrites
            << ", \"derivedEdges\": " << m_LastBuildStats.DerivedEdges
            << ", \"orderSensitiveResults\": " << m_LastBuildStats.OrderSensitiveResults
            << " },\n";

        const auto buildDiagnosticKindToString = [](const BuildDiagnosticKind kind)
        {
            switch (kind)
            {
                case BuildDiagnosticKind::RegistrationOrderSensitivity:
                    return "RegistrationOrderSensitivity";
            }

            return "Unknown";
        };

        out << "  \"buildDiagnostics\": [\n";
        for (sizet i = 0; i < m_BuildDiagnostics.Num(); ++i)
        {
            const auto& diagnostic = m_BuildDiagnostics[i];
            out << "    { \"kind\": \"" << buildDiagnosticKindToString(diagnostic.Kind)
                << "\", \"resource\": \"" << jsonEscape(diagnostic.Resource.ToView())
                << "\", \"currentBeforePass\": \"" << jsonEscape(diagnostic.CurrentBeforePass.ToView())
                << "\", \"currentAfterPass\": \"" << jsonEscape(diagnostic.CurrentAfterPass.ToView())
                << "\", \"alternateBeforePass\": \"" << jsonEscape(diagnostic.AlternateBeforePass.ToView())
                << "\", \"alternateAfterPass\": \"" << jsonEscape(diagnostic.AlternateAfterPass.ToView())
                << "\", \"message\": \"" << jsonEscape(diagnostic.Message.ToView()) << "\" }";
            if (i + 1 < m_BuildDiagnostics.Num())
                out << ",";
            out << "\n";
        }
        out << "  ],\n";

        out << "  \"passOrder\": [";
        for (sizet i = 0; i < m_ExecutionOrder.Num(); ++i)
        {
            out << "\"" << jsonEscape(m_ExecutionOrder[i].ToView()) << "\"";
            if (i + 1 < m_ExecutionOrder.Num())
                out << ", ";
        }
        out << "],\n";

        out << "  \"culledPasses\": [";
        for (sizet i = 0; i < m_CulledPasses.Num(); ++i)
        {
            out << "\"" << jsonEscape(m_CulledPasses[i].ToView()) << "\"";
            if (i + 1 < m_CulledPasses.Num())
                out << ", ";
        }
        out << "],\n";

        // Per-pass work-type and async-compute flags.
        out << "  \"passFlags\": [\n";
        for (sizet i = 0; i < m_ExecutionOrder.Num(); ++i)
        {
            const auto& passName = m_ExecutionOrder[i];
            const auto workType = passWorkTypeToString(GetGraphEntryWorkType(passName.ToView()));
            const auto asyncCandidate = IsGraphEntryAsyncComputeCandidate(passName.ToView());
            out << "    { \"pass\": \"" << jsonEscape(passName.ToView())
                << "\", \"workType\": \"" << workType
                << "\", \"asyncComputeCandidate\": " << (asyncCandidate ? "true" : "false") << " }";
            if (i + 1 < m_ExecutionOrder.Num())
                out << ",";
            out << "\n";
        }
        out << "  ],\n";

        out << "  \"passAuthoring\": [\n";
        for (sizet i = 0; i < passAuthoringRows.size(); ++i)
        {
            const auto& row = passAuthoringRows[i];
            out << "    { \"pass\": \"" << jsonEscape(row.PassName)
                << "\", \"reachable\": " << (row.Reachable ? "true" : "false") << " }";
            if (i + 1 < passAuthoringRows.size())
                out << ",";
            out << "\n";
        }
        out << "  ],\n";

        out << "  \"plannedBarriers\": [\n";
        for (sizet i = 0; i < m_PlannedBarriers.Num(); ++i)
        {
            const auto& barrier = m_PlannedBarriers[i];
            out << "    { \"beforePass\": \"" << jsonEscape(barrier.BeforePass.ToView())
                << "\", \"resource\": \"" << jsonEscape(barrier.Resource.ToView())
                << "\", \"flags\": " << std::to_underlying(barrier.Flags)
                << ", \"range\": " << subresourceRangeToJson(barrier.Range) << " }";
            if (i + 1 < m_PlannedBarriers.Num())
                out << ",";
            out << "\n";
        }
        out << "  ],\n";

        out << "  \"barrierDiagnostics\": [\n";
        for (sizet i = 0; i < m_BarrierDiagnostics.Num(); ++i)
        {
            const auto& diagnostic = m_BarrierDiagnostics[i];
            out << "    { \"kind\": \"" << barrierDiagnosticKindToString(diagnostic.Kind)
                << "\", \"pass\": \"" << jsonEscape(diagnostic.PassName.ToView())
                << "\", \"resource\": \"" << jsonEscape(diagnostic.Resource.ToView())
                << "\", \"message\": \"" << jsonEscape(diagnostic.Message.ToView()) << "\" }";
            if (i + 1 < m_BarrierDiagnostics.Num())
                out << ",";
            out << "\n";
        }
        out << "  ],\n";

        out << "  \"resources\": [\n";
        for (sizet i = 0; i < m_RegisteredResources.Num(); ++i)
        {
            const auto& resource = m_RegisteredResources[i];
            u32 textureID = 0;
            u32 bufferID = 0;
            u32 framebufferID = 0;
            u32 framebufferColor0ID = 0;
            if (resource.TextureHandle.IsValid())
                textureID = ResolveTexture(resource.TextureHandle);
            if (resource.BufferHandle.IsValid())
                bufferID = ResolveBuffer(resource.BufferHandle);
            if (resource.FramebufferHandle.IsValid())
            {
                if (auto fb = ResolveFramebuffer(resource.FramebufferHandle))
                {
                    framebufferID = fb->GetRendererID();
                    framebufferColor0ID = fb->GetColorAttachmentRendererID(0);
                }
            }
            out << "    { \"name\": \"" << jsonEscape(resource.Name.ToView())
                << "\", \"kind\": \"" << ToString(resource.Desc.Kind)
                << "\", \"imported\": " << (resource.Desc.Imported ? "true" : "false")
                << ", \"isHistory\": " << (IsHistoryTextureResource(resource.Name.ToView()) ? "true" : "false")
                << ", \"hasExternalBacking\": " << (resource.HasExternalBacking ? "true" : "false")
                << ", \"textureID\": " << textureID
                << ", \"bufferID\": " << bufferID
                << ", \"framebufferID\": " << framebufferID
                << ", \"framebufferColor0ID\": " << framebufferColor0ID << " }";
            if (i + 1 < m_RegisteredResources.Num())
                out << ",";
            out << "\n";
        }
        out << "  ],\n";

        out << "  \"externalTextureSinkContracts\": [\n";
        for (sizet i = 0; i < m_ExternalTextureSinkContracts.Num(); ++i)
        {
            const auto& contract = m_ExternalTextureSinkContracts[i];
            out << "    { \"sourceResource\": \"" << jsonEscape(contract.SourceResource.ToView())
                << "\", \"sourceKind\": \"" << ToString(contract.SourceKind)
                << "\", \"colorAttachmentIndex\": " << contract.ColorAttachmentIndex
                << ", \"sourceReachable\": " << (contract.SourceReachable ? "true" : "false") << " }";
            if (i + 1 < m_ExternalTextureSinkContracts.Num())
                out << ",";
            out << "\n";
        }
        out << "  ],\n";

        out << "  \"temporalHistoryContracts\": [\n";
        for (sizet i = 0; i < m_TemporalHistoryContracts.Num(); ++i)
        {
            const auto& contract = m_TemporalHistoryContracts[i];
            out << "    { \"historyResource\": \"" << jsonEscape(contract.HistoryResource.ToView())
                << "\", \"sourceResource\": \"" << jsonEscape(contract.SourceResource.ToView())
                << "\", \"sourceKind\": \"" << (contract.Kind == TemporalHistoryContract::SourceKind::Texture ? "Texture" : "Framebuffer")
                << "\", \"colorAttachmentIndex\": " << contract.ColorAttachmentIndex
                << ", \"historyImported\": " << (contract.HistoryImported ? "true" : "false")
                << ", \"sourceReachable\": " << (contract.SourceReachable ? "true" : "false") << " }";
            if (i + 1 < m_TemporalHistoryContracts.Num())
                out << ",";
            out << "\n";
        }
        out << "  ],\n";

        out << "  \"lifetimes\": [\n";
        {
            std::vector<std::string> resourceNames;
            resourceNames.reserve(lifetimeByResource.size());
            for (const auto& [resource, info] : lifetimeByResource)
                resourceNames.push_back(resource);
            std::ranges::sort(resourceNames);

            for (sizet i = 0; i < resourceNames.size(); ++i)
            {
                const auto& resource = resourceNames[i];
                const auto& info = lifetimeByResource.at(resource);
                out << "    { \"resource\": \"" << jsonEscape(resource)
                    << "\", \"firstPass\": \"" << jsonEscape(info.FirstPass)
                    << "\", \"lastPass\": \"" << jsonEscape(info.LastPass)
                    << "\", \"firstIndex\": " << info.FirstIndex
                    << ", \"lastIndex\": " << info.LastIndex
                    << ", \"readCount\": " << info.ReadCount
                    << ", \"writeCount\": " << info.WriteCount << " }";
                if (i + 1 < resourceNames.size())
                    out << ",";
                out << "\n";
            }
        }
        out << "  ],\n";

        out << "  \"accessModes\": [\n";
        {
            RGTransparentStringSet allResources;
            for (const auto& [resource, modes] : readModesByResource)
                allResources.insert(resource);
            for (const auto& [resource, modes] : writeModesByResource)
                allResources.insert(resource);

            std::vector<std::string> resources;
            resources.reserve(allResources.size());
            for (const auto& resource : allResources)
                resources.push_back(resource);
            std::ranges::sort(resources);

            for (sizet i = 0; i < resources.size(); ++i)
            {
                const auto& resource = resources[i];
                out << "    { \"resource\": \"" << jsonEscape(resource) << "\", \"reads\": [";

                std::vector<std::string> readModes;
                if (const auto readsIt = readModesByResource.find(resource); readsIt != readModesByResource.end())
                {
                    readModes.assign(readsIt->second.begin(), readsIt->second.end());
                    std::ranges::sort(readModes);
                }
                for (sizet modeIdx = 0; modeIdx < readModes.size(); ++modeIdx)
                {
                    out << "\"" << jsonEscape(readModes[modeIdx]) << "\"";
                    if (modeIdx + 1 < readModes.size())
                        out << ", ";
                }

                out << "], \"writes\": [";
                std::vector<std::string> writeModes;
                if (const auto writesIt = writeModesByResource.find(resource); writesIt != writeModesByResource.end())
                {
                    writeModes.assign(writesIt->second.begin(), writesIt->second.end());
                    std::ranges::sort(writeModes);
                }
                for (sizet modeIdx = 0; modeIdx < writeModes.size(); ++modeIdx)
                {
                    out << "\"" << jsonEscape(writeModes[modeIdx]) << "\"";
                    if (modeIdx + 1 < writeModes.size())
                        out << ", ";
                }

                out << "] }";
                if (i + 1 < resources.size())
                    out << ",";
                out << "\n";
            }
        }
        out << "  ],\n";

        out << "  \"aliases\": [\n";
        for (sizet i = 0; i < m_TransientPlan.Num(); ++i)
        {
            const auto& plan = m_TransientPlan[i];
            out << "    { \"resource\": \"" << jsonEscape(plan.Resource.ToView())
                << "\", \"kind\": \"" << ToString(plan.Kind)
                << "\", \"aliasGroup\": \"" << jsonEscape(plan.AliasGroup.ToView())
                << "\", \"aliasSlot\": "
                << (plan.AliasSlot == std::numeric_limits<u32>::max() ? -1 : static_cast<i64>(plan.AliasSlot))
                << ", \"reachable\": " << (plan.Reachable ? "true" : "false")
                << ", \"willAllocate\": " << (plan.WillAllocate ? "true" : "false")
                << ", \"skipReason\": \"" << jsonEscape(plan.SkipReason.ToView())
                << "\", \"firstPass\": \"" << jsonEscape(plan.FirstPass.ToView())
                << "\", \"lastPass\": \"" << jsonEscape(plan.LastPass.ToView())
                << "\", \"firstIndex\": "
                << (plan.FirstPassIndex == std::numeric_limits<u32>::max() ? -1 : static_cast<i64>(plan.FirstPassIndex))
                << ", \"lastIndex\": "
                << (plan.FirstPassIndex == std::numeric_limits<u32>::max() ? -1 : static_cast<i64>(plan.LastPassIndex))
                << ", \"estimatedBytes\": " << plan.EstimatedBytes
                << " }";
            if (i + 1 < m_TransientPlan.Num())
                out << ",";
            out << "\n";
        }
        out << "  ],\n";

        out << "  \"timingSummary\": { "
            << "\"executedPasses\": " << executedPassCount
            << ", \"culledPasses\": " << m_CulledPasses.Num()
            << ", \"totalCpuMs\": " << totalCpuMs
            << ", \"averageCpuMs\": " << averageCpuMs
            << ", \"maxCpuMs\": " << maxCpuMs
            << ", \"maxPass\": \"" << jsonEscape(maxPassName)
            << "\" },\n";

        out << "  \"executionTimeline\": [\n";
        for (sizet i = 0; i < m_ExecutionOrder.Num(); ++i)
        {
            const auto& passName = m_ExecutionOrder[i];
            const auto isCulled = culledPasses.contains(passName);
            const auto timingIt = cpuMsByPass.find(passName);
            const auto executed = timingIt != cpuMsByPass.end();
            const auto cpuMs = executed ? timingIt->second : 0.0;
            const auto workType = passWorkTypeToString(GetGraphEntryWorkType(passName.ToView()));
            const auto asyncCandidate = IsGraphEntryAsyncComputeCandidate(passName.ToView());

            out << "    { \"pass\": \"" << jsonEscape(passName.ToView())
                << "\", \"orderIndex\": " << i
                << ", \"culled\": " << (isCulled ? "true" : "false")
                << ", \"executed\": " << (executed ? "true" : "false")
                << ", \"cpuMs\": " << cpuMs
                << ", \"workType\": \"" << workType << "\""
                << ", \"asyncComputeCandidate\": " << (asyncCandidate ? "true" : "false") << " }";
            if (i + 1 < m_ExecutionOrder.Num())
                out << ",";
            out << "\n";
        }
        out << "  ],\n";

        out << "  \"timingStatsByPass\": {\n";
        for (sizet i = 0; i < m_ExecutionOrder.Num(); ++i)
        {
            const auto& passName = m_ExecutionOrder[i];
            const auto isCulled = culledPasses.contains(passName);
            const auto timingIt = cpuMsByPass.find(passName);
            const auto executed = timingIt != cpuMsByPass.end();
            const auto cpuMs = executed ? timingIt->second : 0.0;
            const auto workType = passWorkTypeToString(GetGraphEntryWorkType(passName.ToView()));
            const auto asyncCandidate = IsGraphEntryAsyncComputeCandidate(passName.ToView());

            out << "    \"" << jsonEscape(passName.ToView())
                << "\": { \"orderIndex\": " << i
                << ", \"executed\": " << (executed ? "true" : "false")
                << ", \"culled\": " << (isCulled ? "true" : "false")
                << ", \"cpuMs\": " << cpuMs
                << ", \"workType\": \"" << workType << "\""
                << ", \"asyncComputeCandidate\": " << (asyncCandidate ? "true" : "false") << " }";
            if (i + 1 < m_ExecutionOrder.Num())
                out << ",";
            out << "\n";
        }
        out << "  },\n";

        out << "  \"timingDigest\": { "
            << "\"version\": 1"
            << ", \"unit\": \"cpuUs\""
            << ", \"entryCount\": " << timingDigestEntries.size()
            << ", \"concat\": \"" << jsonEscape(timingDigestConcat)
            << "\" },\n";

        out << "  \"resourceDigest\": { "
            << "\"version\": 1"
            << ", \"entryCount\": " << resourceDigestEntries.size()
            << ", \"resourceCount\": " << m_RegisteredResources.Num()
            << ", \"lifetimeCount\": " << lifetimeByResource.size()
            << ", \"accessCount\": " << resourceDigestAccessCount
            << ", \"aliasCount\": " << m_TransientPlan.Num()
            << ", \"externallyBackedTransientRootCount\": " << externallyBackedTransientRootCount
            << ", \"externallyBackedResourceCount\": " << externallyBackedResourceCount
            << ", \"concat\": \"" << jsonEscape(resourceDigestConcat)
            << "\" },\n";

        out << "  \"barrierDigest\": { "
            << "\"version\": 1"
            << ", \"plannedCount\": " << m_PlannedBarriers.Num()
            << ", \"diagnosticCount\": " << m_BarrierDiagnostics.Num()
            << ", \"missingProducerCount\": " << missingProducerCount
            << ", \"culledProducerCount\": " << culledProducerCount
            << ", \"unmappedTransitionCount\": " << unmappedTransitionCount
            << ", \"staleExtractionCount\": " << staleExtractionCount
            << ", \"extractionOfCulledCount\": " << extractionOfCulledCount
            << ", \"flagsOr\": " << barrierFlagsOr
            << ", \"entryCount\": " << barrierDigestEntries.size()
            << ", \"concat\": \"" << jsonEscape(barrierDigestConcat)
            << "\" },\n";

        const auto graphDigestConcat = std::string("passes=") + std::to_string(m_ExecutionOrder.Num()) +
                                       ";resources=" + std::to_string(m_RegisteredResources.Num()) +
                                       ";culled=" + std::to_string(m_CulledPasses.Num()) +
                                       ";barriers=" + std::to_string(m_PlannedBarriers.Num()) +
                                       ";diags=" + std::to_string(m_BarrierDiagnostics.Num()) +
                                       ";aliases=" + std::to_string(m_TransientPlan.Num()) +
                                       ";timings=" + std::to_string(m_LastExecutionTimings.Num()) +
                                       ";compute=" + std::to_string(computePassCount) +
                                       ";asyncCandidates=" + std::to_string(asyncComputeCandidateCount) +
                                       ";histories=" + std::to_string(historyResourceCount) +
                                       ";externalBackingRoots=" + std::to_string(externallyBackedTransientRootCount) +
                                       ";externalBackingResources=" + std::to_string(externallyBackedResourceCount) +
                                       ";externalTextureSinks=" + std::to_string(externalTextureSinkContractCount) +
                                       ";historyContracts=" + std::to_string(m_TemporalHistoryContracts.Num()) +
                                       ";batches=" + std::to_string(dumpBatches.Num()) +
                                       ";batchInputResources=" + std::to_string(batchInputResourceCount) +
                                       ";batchOutputResources=" + std::to_string(batchOutputResourceCount) +
                                       ";submissionCommands=" + std::to_string(submissionPlan.Num()) +
                                       ";transitions=" + std::to_string(resourceTransitionCount) +
                                       ";crossLaneSync=" + std::to_string(crossLaneSyncCount) +
                                       ";lifetimes=" + std::to_string(resourceLifetimeCount) +
                                       ";subresourceRanges=present" +
                                       ";resolveFailures=" + std::to_string(resolveFailureCount);

        out << "  \"graphDigest\": { "
            << "\"version\": 1"
            << ", \"concat\": \"" << jsonEscape(graphDigestConcat)
            << "\" },\n";

        // Async-compute batches with cross-boundary resource deps.
        out << "  \"asyncBatches\": [\n";
        for (sizet bi = 0; bi < dumpBatches.Num(); ++bi)
        {
            const auto& batch = dumpBatches[bi];
            out << "    {\n";
            out << "      \"lane\": \"" << queueLaneToString(batch.Lane) << "\",\n";

            // ComputePasses array
            out << "      \"computePasses\": [";
            for (sizet pi = 0; pi < batch.ComputeNodes.Num(); ++pi)
            {
                out << "\"" << jsonEscape(batch.ComputeNodes[pi].ToView()) << "\"";
                if (pi + 1 < batch.ComputeNodes.Num())
                    out << ", ";
            }
            out << "],\n";

            // WaitPasses array
            out << "      \"waitPasses\": [";
            for (sizet pi = 0; pi < batch.WaitNodes.Num(); ++pi)
            {
                out << "\"" << jsonEscape(batch.WaitNodes[pi].ToView()) << "\"";
                if (pi + 1 < batch.WaitNodes.Num())
                    out << ", ";
            }
            out << "],\n";

            // SignalPasses array
            out << "      \"signalPasses\": [";
            for (sizet pi = 0; pi < batch.SignalNodes.Num(); ++pi)
            {
                out << "\"" << jsonEscape(batch.SignalNodes[pi].ToView()) << "\"";
                if (pi + 1 < batch.SignalNodes.Num())
                    out << ", ";
            }
            out << "],\n";

            // InputResources array
            out << "      \"inputResources\": [\n";
            for (sizet ri = 0; ri < batch.InputResources.Num(); ++ri)
            {
                const auto& dep = batch.InputResources[ri];
                out << "        { \"resource\": \"" << jsonEscape(dep.ResourceName.ToView())
                    << "\", \"externalPass\": \"" << jsonEscape(dep.ExternalNode.ToView()) << "\" }";
                if (ri + 1 < batch.InputResources.Num())
                    out << ",";
                out << "\n";
            }
            out << "      ],\n";

            // OutputResources array
            out << "      \"outputResources\": [\n";
            for (sizet ri = 0; ri < batch.OutputResources.Num(); ++ri)
            {
                const auto& dep = batch.OutputResources[ri];
                out << "        { \"resource\": \"" << jsonEscape(dep.ResourceName.ToView())
                    << "\", \"externalPass\": \"" << jsonEscape(dep.ExternalNode.ToView()) << "\" }";
                if (ri + 1 < batch.OutputResources.Num())
                    out << ",";
                out << "\n";
            }
            out << "      ]\n";

            out << "    }";
            if (bi + 1 < dumpBatches.Num())
                out << ",";
            out << "\n";
        }
        out << "  ],\n";

        // Pre-linearized submission command stream with
        // batch sync/resource metadata.
        out << "  \"submissionPlan\": [\n";
        for (sizet ci = 0; ci < submissionPlan.Num(); ++ci)
        {
            const auto& cmd = submissionPlan[ci];
            out << "    { \"kind\": \"" << submissionCommandKindToString(cmd.CommandKind)
                << "\", \"lane\": \"" << queueLaneToString(cmd.Lane) << "\"";

            if (cmd.CommandKind == SubmissionCommand::Kind::Pass)
            {
                out << ", \"pass\": \"" << jsonEscape(cmd.NodeName.ToView())
                    << "\", \"workType\": \"" << passWorkTypeToString(cmd.WorkType) << "\"";
            }
            else if (cmd.CommandKind == SubmissionCommand::Kind::MemoryBarrier)
            {
                out << ", \"flags\": " << std::to_underlying(cmd.Barriers);
            }
            else if (cmd.CommandKind == SubmissionCommand::Kind::FenceWait ||
                     cmd.CommandKind == SubmissionCommand::Kind::FenceSignal)
            {
                out << ", \"fenceEdges\": [";
                for (sizet i = 0; i < cmd.FenceEdges.Num(); ++i)
                {
                    const auto& edge = cmd.FenceEdges[i];
                    out << "{ \"index\": " << edge.Index
                        << ", \"producerPass\": \"" << jsonEscape(edge.ProducerPass.ToView())
                        << "\", \"consumerPass\": \"" << jsonEscape(edge.ConsumerPass.ToView())
                        << "\", \"producerLane\": \"" << queueLaneToString(edge.ProducerLane)
                        << "\", \"consumerLane\": \"" << queueLaneToString(edge.ConsumerLane)
                        << "\", \"resources\": [";
                    for (sizet resourceIndex = 0; resourceIndex < edge.Resources.Num(); ++resourceIndex)
                    {
                        out << "\"" << jsonEscape(edge.Resources[resourceIndex].ToView()) << "\"";
                        if (resourceIndex + 1 < edge.Resources.Num())
                            out << ", ";
                    }
                    out << "] }";
                    if (i + 1 < cmd.FenceEdges.Num())
                        out << ", ";
                }
                out << "]";
            }
            else if (cmd.CommandKind == SubmissionCommand::Kind::BatchBegin ||
                     cmd.CommandKind == SubmissionCommand::Kind::BatchEnd)
            {
                out << ", \"batchIndex\": " << cmd.BatchIndex;

                out << ", \"waitPasses\": [";
                for (sizet i = 0; i < cmd.WaitNodes.Num(); ++i)
                {
                    out << "\"" << jsonEscape(cmd.WaitNodes[i].ToView()) << "\"";
                    if (i + 1 < cmd.WaitNodes.Num())
                        out << ", ";
                }
                out << "]";

                out << ", \"signalPasses\": [";
                for (sizet i = 0; i < cmd.SignalNodes.Num(); ++i)
                {
                    out << "\"" << jsonEscape(cmd.SignalNodes[i].ToView()) << "\"";
                    if (i + 1 < cmd.SignalNodes.Num())
                        out << ", ";
                }
                out << "]";

                out << ", \"inputResources\": [";
                for (sizet i = 0; i < cmd.InputResources.Num(); ++i)
                {
                    const auto& dep = cmd.InputResources[i];
                    out << "{ \"resource\": \"" << jsonEscape(dep.ResourceName.ToView())
                        << "\", \"externalPass\": \"" << jsonEscape(dep.ExternalNode.ToView()) << "\" }";
                    if (i + 1 < cmd.InputResources.Num())
                        out << ", ";
                }
                out << "]";

                out << ", \"outputResources\": [";
                for (sizet i = 0; i < cmd.OutputResources.Num(); ++i)
                {
                    const auto& dep = cmd.OutputResources[i];
                    out << "{ \"resource\": \"" << jsonEscape(dep.ResourceName.ToView())
                        << "\", \"externalPass\": \"" << jsonEscape(dep.ExternalNode.ToView()) << "\" }";
                    if (i + 1 < cmd.OutputResources.Num())
                        out << ", ";
                }
                out << "]";
            }
            else
            {
                // No additional handling required.
            }

            out << " }";
            if (ci + 1 < submissionPlan.Num())
                out << ",";
            out << "\n";
        }
        out << "  ],\n";

        // Resource transition records.
        out << "  \"resourceTransitions\": [\n";
        for (sizet ri = 0; ri < dumpTransitions.Num(); ++ri)
        {
            const auto& tr = dumpTransitions[ri];
            out << "    { \"resource\": \"" << jsonEscape(tr.ResourceName.ToView())
                << "\", \"producerPass\": \"" << jsonEscape(tr.ProducerPass.ToView())
                << "\", \"consumerPass\": \"" << jsonEscape(tr.ConsumerPass.ToView())
                << "\", \"fromAccess\": \"" << accessToString(tr.FromAccess)
                << "\", \"toAccess\": \"" << accessToString(tr.ToAccess)
                << "\", \"flags\": " << std::to_underlying(tr.Flags)
                << ", \"range\": " << subresourceRangeToJson(tr.Range)
                << ", \"readWhileAttached\": " << (tr.ReadWhileAttached ? "true" : "false")
                << ", \"isCrossLane\": " << (tr.IsCrossLane ? "true" : "false")
                << ", \"producerLane\": \"" << queueLaneToString(tr.ProducerLane)
                << "\", \"consumerLane\": \"" << queueLaneToString(tr.ConsumerLane)
                << "\" }";
            if (ri + 1 < dumpTransitions.Num())
                out << ",";
            out << "\n";
        }
        out << "  ],\n";

        // Resource lifetime records.
        out << "  \"resourceLifetimes\": [\n";
        for (sizet li = 0; li < dumpLifetimes.Num(); ++li)
        {
            const auto& lt = dumpLifetimes[li];
            out << "    { \"resource\": \"" << jsonEscape(lt.ResourceName.ToView())
                << "\", \"isImported\": " << (lt.IsImported ? "true" : "false")
                << ", \"isExtracted\": " << (lt.IsExtracted ? "true" : "false")
                << ", \"isHistory\": " << (lt.IsHistory ? "true" : "false")
                << ", \"isTransient\": " << (lt.IsTransient ? "true" : "false")
                << ", \"hasExternalBacking\": " << (lt.HasExternalBacking ? "true" : "false")
                << ", \"firstWritePassIndex\": "
                << (lt.FirstWritePassIndex == std::numeric_limits<u32>::max()
                        ? -1
                        : static_cast<i64>(lt.FirstWritePassIndex))
                << ", \"lastReadPassIndex\": "
                << (lt.LastReadPassIndex == std::numeric_limits<u32>::max()
                        ? -1
                        : static_cast<i64>(lt.LastReadPassIndex))
                << ", \"firstWritePass\": \"" << jsonEscape(lt.FirstWritePass.ToView())
                << "\", \"lastReadPass\": \"" << jsonEscape(lt.LastReadPass.ToView())
                << "\", \"firstWriteUsage\": \"" << writeUsageToString(lt.FirstWriteUsage)
                << "\", \"lastReadUsage\": \"" << readUsageToString(lt.LastReadUsage)
                << "\" }";
            if (li + 1 < dumpLifetimes.Num())
                out << ",";
            out << "\n";
        }
        out << "  ],\n";

        out << "  \"resolveFailures\": [\n";
        for (sizet i = 0; i < m_ResolveFailures.Num(); ++i)
        {
            const auto& failure = m_ResolveFailures[i];
            out << "    { \"pass\": \"" << jsonEscape(failure.PassName.ToView())
                << "\", \"reason\": \"" << jsonEscape(failure.Reason.ToView())
                << "\", \"count\": " << failure.Count << " }";
            if (i + 1 < m_ResolveFailures.Num())
                out << ",";
            out << "\n";
        }
        out << "  ],\n";

        // Debug block — LLM-friendly diagnostic snapshot answering the
        // single most common question: "why isn't the rendered output what
        // I expect?". Contains FinalRenderPass's selected primary input,
        // active base-name aliases, and per-pass enabled/ready/culled
        // status with derived cull reasons.
        out << "  \"debug\": {\n";
        {
            // FinalPass selected input — the resource that actually reaches
            // the swap chain this frame. (Class is FinalRenderPass but the
            // pipeline registers it under "FinalPass".)
            std::string finalFb;
            std::string finalTex;
            if (!m_FinalPassName.IsEmpty())
            {
                if (const auto finalIt = m_NodeLookup.find(m_FinalPassName.ToStdString());
                    finalIt != m_NodeLookup.end() && finalIt->second)
                {
                    finalFb = ReverseResolveFramebufferName(finalIt->second->GetPrimaryInputFramebufferHandle()).ToStdString();
                    finalTex = ReverseResolveTextureName(finalIt->second->GetPrimaryInputTextureHandle()).ToStdString();
                }
            }
            out << "    \"finalPassInput\": { "
                << "\"framebuffer\": \"" << jsonEscape(finalFb)
                << "\", \"texture\": \"" << jsonEscape(finalTex) << "\" },\n";

            // Alias map snapshot. Empty objects when no aliases active.
            // Maps are u32->u32 internally; resolve through the interner once
            // here for emission. std::map for deterministic JSON ordering.
            const auto writeAliasMap = [this, &out, &jsonEscape](const char* label,
                                                                 const std::unordered_map<u32, u32>& aliases,
                                                                 bool trailingComma)
            {
                std::map<std::string, std::string> sorted;
                for (const auto& [aliasId, targetId] : aliases)
                    sorted.emplace(std::string(m_ResourceNames.NameOf(aliasId)),
                                   std::string(m_ResourceNames.NameOf(targetId)));
                out << "    \"" << label << "\": {";
                sizet idx = 0;
                for (const auto& [aliasName, targetName] : sorted)
                {
                    out << " \"" << jsonEscape(aliasName) << "\": \"" << jsonEscape(targetName) << "\"";
                    if (++idx < sorted.size())
                        out << ",";
                }
                out << " }";
                if (trailingComma)
                    out << ",";
                out << "\n";
            };
            writeAliasMap("framebufferAliases", m_FramebufferBaseNameAliases, true);
            writeAliasMap("textureAliases", m_TextureBaseNameAliases, true);

            // Per-pass diagnostics: enabled / ready / culled + primary I/O
            // handle resolutions + derived cull reason. Stable order =
            // execution order, then any registered passes that didn't make
            // it into the execution plan (culled with no scheduled slot).
            out << "    \"passDiagnostics\": [\n";
            std::vector<std::string> diagOrder;
            diagOrder.reserve(m_NodeLookup.size());
            RGTransparentStringSet emittedInDiag;
            for (const auto& passName : m_ExecutionOrder)
            {
                diagOrder.push_back(std::string(passName));
                emittedInDiag.insert(std::string(passName));
            }
            for (const auto& [passName, _node] : m_NodeLookup)
            {
                if (!emittedInDiag.contains(passName))
                {
                    diagOrder.push_back(passName);
                    emittedInDiag.insert(passName);
                }
            }
            std::sort(diagOrder.begin() + static_cast<std::ptrdiff_t>(m_ExecutionOrder.Num()),
                      diagOrder.end());

            const auto deriveCullReason = [this, &culledPasses](std::string_view passName) -> std::string
            {
                std::vector<const ResourceInfo*> writtenResources;
                for (const auto& info : m_RegisteredResources)
                {
                    if (info.Producers.ContainsByPredicate([&](const FString& producer)
                                                           { return producer.ToView() == passName; }))
                        writtenResources.push_back(&info);
                }
                if (writtenResources.empty())
                    return "no declared outputs";

                for (const auto* info : writtenResources)
                {
                    for (const auto& consumer : info->Consumers)
                    {
                        if (!culledPasses.contains(consumer.ToStdString()))
                            return "indirectly unreachable";
                    }
                }
                return "no downstream reader";
            };

            for (sizet pi = 0; pi < diagOrder.size(); ++pi)
            {
                const auto& passName = diagOrder[pi];
                const auto nodeIt = m_NodeLookup.find(passName);
                const auto node = nodeIt != m_NodeLookup.end() ? nodeIt->second : Ref<RenderGraphNode>{};
                const bool culled = culledPasses.contains(passName);
                const bool enabled = node ? node->IsEnabled() : false;
                const bool ready = node ? node->IsReadyForExecution() : false;

                const auto inFb = node ? node->GetPrimaryInputFramebufferHandle() : RGFramebufferHandle{};
                const auto inTex = node ? node->GetPrimaryInputTextureHandle() : RGTextureHandle{};
                const auto outFb = node ? node->GetPrimaryOutputFramebufferHandle() : RGFramebufferHandle{};
                const auto outTex = node ? node->GetPrimaryOutputTextureHandle() : RGTextureHandle{};

                out << "      { \"pass\": \"" << jsonEscape(passName)
                    << "\", \"isEnabled\": " << (enabled ? "true" : "false")
                    << ", \"isReady\": " << (ready ? "true" : "false")
                    << ", \"isCulled\": " << (culled ? "true" : "false")
                    << ", \"cullReason\": \"" << jsonEscape(culled ? deriveCullReason(passName) : std::string{})
                    << "\", \"primaryInputFramebuffer\": \"" << jsonEscape(ReverseResolveFramebufferName(inFb).ToView())
                    << "\", \"primaryInputTexture\": \"" << jsonEscape(ReverseResolveTextureName(inTex).ToView())
                    << "\", \"primaryOutputFramebuffer\": \"" << jsonEscape(ReverseResolveFramebufferName(outFb).ToView())
                    << "\", \"primaryOutputTexture\": \"" << jsonEscape(ReverseResolveTextureName(outTex).ToView())
                    << "\" }";
                if (pi + 1 < diagOrder.size())
                    out << ",";
                out << "\n";
            }
            out << "    ]\n";
        }
        out << "  },\n";

        out << "  \"timings\": [\n";
        for (sizet i = 0; i < m_LastExecutionTimings.Num(); ++i)
        {
            const auto& timing = m_LastExecutionTimings[i];
            const auto passOrderIt = passOrderIndexByName.find(timing.NodeName.ToStdString());
            const auto orderIndex = passOrderIt != passOrderIndexByName.end()
                                        ? static_cast<i64>(passOrderIt->second)
                                        : -1;
            out << "    { \"pass\": \"" << jsonEscape(timing.NodeName.ToView())
                << "\", \"orderIndex\": " << orderIndex
                << ", \"cpuMs\": " << timing.CpuMs << " }";
            if (i + 1 < m_LastExecutionTimings.Num())
                out << ",";
            out << "\n";
        }
        out << "  ],\n";
        // The out-of-band schedule (#1331), the same document
        // olo_render_graph_schedule returns.
        out << "  \"outOfBandSchedule\": " << ExportOutOfBandScheduleJson() << "\n";
        out << "}\n";
        out.close();

        OLO_CORE_INFO("RenderGraph::DumpToJson: wrote {} passes and {} resources to '{}'",
                      m_ExecutionOrder.Num(), m_RegisteredResources.Num(), filePath);
        return true;
    }
    // -------------------------------------------------------------------
    // Per-frame graph building
    // -------------------------------------------------------------------

    void RenderGraph::BuildFrameGraph(u64 cacheFingerprint)
    {
        OLO_PROFILE_FUNCTION();
        OLO_PERF_SCOPE_AUTO("RG::BuildFrameGraph");

        // Defensive: if a previous frame aborted after acquiring transient
        // resources, recycle them before compiling the next frame.
        m_TransientPool.ReleaseAll();
        m_TransientPool.Trim(m_TransientPoolMaxBucketSize);

        // Caller-driven cache: when the supplied fingerprint matches the last
        // successful build and no external change has marked the graph dirty,
        // the cached m_PassAccessDeclarations / m_Dependencies / reachability
        // / barrier plan / transient plan / submission plan from the previous
        // frame are still valid. Execute() will walk the cached submission
        // plan unchanged.
        // The tie-break lever changes the execution order without changing a
        // single declaration, so it is part of what a cached build means.
        const bool reverseTieBreak = Levers::RenderGraphReverseTieBreak();
        if (cacheFingerprint != 0u &&
            !m_DependencyGraphDirty &&
            m_HasValidBuildFrameGraphCache &&
            cacheFingerprint == m_LastBuildFrameGraphFingerprint &&
            reverseTieBreak == m_LastBuildReverseTieBreak)
        {
            ++m_BuildCacheCounters.CacheHits;
            return;
        }

        // Cache invariant: while we're rebuilding, the cached fingerprint is
        // not yet valid. We clear m_PassAccessDeclarations / m_Dependencies /
        // etc. below, so if the rebuild fails partway (e.g. cycle detection
        // bails out at UpdateDependencyGraph), the previous frame's cached
        // state is no longer consistent with what's in memory.
        m_HasValidBuildFrameGraphCache = false;

        // Build per-frame declarations and derived dependencies from
        // graph-native node setup callbacks before compiling reachability,
        // barriers, and transient planning.

        m_LastBuildStats = {};
        m_Dependencies = m_ExplicitDependencies;
        m_DependencyGraphDirty = true;
        m_PassAccessDeclarations.clear();
        m_PassSetupAccessDeclarations.clear();
        m_PassFeedbackDeclarations.clear();
        m_PassLifetimeExtensions.clear();
        m_PassOutOfBandDeclarations.clear();
        m_PassDrawDeclarations.clear();
        m_PublishedDrawsDirty = true;
        m_OrderingOnlyEdges.clear();
        m_LastBuildReverseTieBreak = reverseTieBreak;
        m_PassBarrierFlags.clear();
        m_PlannedBarriers.Reset();
        m_BuildDiagnostics.Reset();
        m_BarrierDiagnostics.Reset();
        m_TemporalHistoryContracts.Reset();
        m_ExplicitVersionProducers.clear();
        m_LastWriterPassNameByResource.clear();
        m_LatestTextureHandlesByBaseName.clear();
        m_LatestBufferHandlesByBaseName.clear();
        m_LatestFramebufferHandlesByBaseName.clear();

        RGBuilder builder(*this, m_Blackboard);

        // Per-subresource dependency tracker: resource name → list of (pass, range) slots.
        // Used to derive ordering edges only between passes that actually touch the same
        // subresource (e.g. two passes writing different mips do NOT need an edge).
        struct DepWriterSlot
        {
            std::string PassName;
            RGSubresourceRange Range;
        };
        RGTransparentStringMap<std::vector<DepWriterSlot>> lastWriterByResource;
        // Readers of each resource since its last overlapping write, so the
        // next writer is ordered after them (write-after-read). Without this a
        // pass that overwrites a resource in place was ordered after an
        // earlier reader by registration order alone.
        RGTransparentStringMap<std::vector<DepWriterSlot>> liveReadersByResource;
        const auto graphEntryCount = m_InsertionOrder.Num();
        lastWriterByResource.reserve(graphEntryCount * 4u);
        liveReadersByResource.reserve(graphEntryCount * 4u);

        struct EdgeKey
        {
            std::string BeforePass;
            std::string AfterPass;

            auto operator==(const EdgeKey&) const -> bool = default;
        };

        struct EdgeKeyHasher
        {
            [[nodiscard]] auto operator()(const EdgeKey& key) const -> sizet
            {
                auto beforeHash = std::hash<std::string>{}(key.BeforePass);
                auto afterHash = std::hash<std::string>{}(key.AfterPass);
                return beforeHash ^ (afterHash + 0x9e3779b9u + (beforeHash << 6u) + (beforeHash >> 2u));
            }
        };

        struct DerivedEdgeOrigin
        {
            std::string ResourceName;
            bool FromPassDependency = false;
        };

        using DerivedEdgeMap = std::unordered_map<EdgeKey, DerivedEdgeOrigin, EdgeKeyHasher>;

        struct SimulatedDependencyResult
        {
            RGTransparentStringMap<TArray64<FString>> Dependencies;
            DerivedEdgeMap DerivedEdges;
        };

        RGTransparentStringMap<TArray64<FString>> declaredPassDependenciesByPass;
        declaredPassDependenciesByPass.reserve(graphEntryCount);
        RGTransparentStringMap<TArray64<RGAccessDeclaration>> dependencyAccessesByPass;
        dependencyAccessesByPass.reserve(graphEntryCount);
        std::vector<std::string> processedNodeNames;
        processedNodeNames.reserve(graphEntryCount);

        // Subresource overlap helper (same semantics as in ComputeBarrierPlan).
        auto depRangeOverlaps1D = [](u32 baseA, u32 countA, u32 baseB, u32 countB) -> bool
        {
            if (countA == ~0u || countB == ~0u)
                return true;
            return baseA < baseB + countB && baseB < baseA + countA;
        };
        auto depSubresourceRangesOverlap = [&depRangeOverlaps1D](const RGSubresourceRange& a,
                                                                 const RGSubresourceRange& b) -> bool
        {
            return depRangeOverlaps1D(a.BaseMip, a.MipCount, b.BaseMip, b.MipCount) &&
                   depRangeOverlaps1D(a.BaseLayer, a.LayerCount, b.BaseLayer, b.LayerCount);
        };

        auto accessDeclarationsEqual = [](const RGAccessDeclaration& lhs,
                                          const RGAccessDeclaration& rhs) -> bool
        {
            return lhs.ResourceName == rhs.ResourceName &&
                   lhs.IsWrite == rhs.IsWrite &&
                   lhs.ReadUsage == rhs.ReadUsage &&
                   lhs.WriteUsage == rhs.WriteUsage &&
                   lhs.Range.BaseMip == rhs.Range.BaseMip &&
                   lhs.Range.MipCount == rhs.Range.MipCount &&
                   lhs.Range.BaseLayer == rhs.Range.BaseLayer &&
                   lhs.Range.LayerCount == rhs.Range.LayerCount &&
                   lhs.Range.BaseSlice == rhs.Range.BaseSlice &&
                   lhs.Range.SliceCount == rhs.Range.SliceCount;
        };

        auto appendUniqueAccessDeclaration = [&accessDeclarationsEqual](TArray64<RGAccessDeclaration>& declarations,
                                                                        const RGAccessDeclaration& declaration)
        {
            if (declaration.ResourceName.IsEmpty())
                return;

            if (std::ranges::find_if(declarations,
                                     [&declaration, &accessDeclarationsEqual](const RGAccessDeclaration& existing)
                                     {
                                         return accessDeclarationsEqual(existing, declaration);
                                     }) == declarations.end())
            {
                declarations.Add(declaration);
            }
        };

        auto expandTextureViewAccesses =
            [this, &appendUniqueAccessDeclaration, &depSubresourceRangesOverlap](const TArray64<RGAccessDeclaration>& accesses,
                                                                                 TArray64<RGAccessDeclaration>& dependencyParentReads)
        {
            TArray64<RGAccessDeclaration> expandedAccesses;
            expandedAccesses.Reserve(accesses.Num() * 3);

            const auto isTextureSubresourceView = [](const TextureViewKind kind)
            {
                return kind == TextureViewKind::TextureMip ||
                       kind == TextureViewKind::TextureArrayLayer ||
                       kind == TextureViewKind::TextureCubeFace;
            };

            for (const auto& access : accesses)
            {
                appendUniqueAccessDeclaration(expandedAccesses, access);
                if (access.ResourceName.IsEmpty())
                    continue;

                const auto resourceKey = std::string(access.ResourceName);
                if (const auto viewIt = m_TextureViewDefinitions.find(resourceKey);
                    viewIt != m_TextureViewDefinitions.end())
                {
                    if (isTextureSubresourceView(viewIt->second.Kind))
                    {
                        auto expandedAccess = access;
                        expandedAccess.ResourceName = viewIt->second.ParentResource;
                        expandedAccess.Range = viewIt->second.ParentRange;
                        appendUniqueAccessDeclaration(expandedAccesses, expandedAccess);
                    }
                    else if (viewIt->second.Kind == TextureViewKind::TextureMultisampleResolve &&
                             !viewIt->second.BackingResource.IsEmpty())
                    {
                        auto expandedAccess = access;
                        expandedAccess.ResourceName = viewIt->second.BackingResource;
                        expandedAccess.Range = RGSubresourceRange::Full();
                        appendUniqueAccessDeclaration(expandedAccesses, expandedAccess);
                    }
                    else if (!access.IsWrite &&
                             (viewIt->second.Kind == TextureViewKind::FramebufferColorAttachment ||
                              viewIt->second.Kind == TextureViewKind::FramebufferDepthAttachment))
                    {
                        // A view can be created in a consumer's Setup, after
                        // the parent writer was expanded. Retain that writer
                        // dependency even when it never saw this view name.
                        // This is only an ordering access. Feeding it to the
                        // barrier planner would invent a first-use parent read
                        // even when a copy already produced the attachment.
                        auto expandedAccess = access;
                        expandedAccess.ResourceName = viewIt->second.ParentResource;
                        appendUniqueAccessDeclaration(dependencyParentReads, expandedAccess);
                    }

                    continue;
                }

                for (const auto& [viewName, viewDef] : m_TextureViewDefinitions)
                {
                    if (viewDef.ParentResource != access.ResourceName)
                        continue;

                    if (isTextureSubresourceView(viewDef.Kind) &&
                        !depSubresourceRangesOverlap(access.Range, viewDef.ParentRange))
                    {
                        continue;
                    }

                    auto expandedAccess = access;
                    expandedAccess.ResourceName = viewName;
                    if (isTextureSubresourceView(viewDef.Kind) ||
                        viewDef.Kind == TextureViewKind::TextureMultisampleResolve)
                        expandedAccess.Range = RGSubresourceRange::Full();
                    appendUniqueAccessDeclaration(expandedAccesses, expandedAccess);
                }
            }

            return expandedAccesses;
        };

        // `orderingOnly`: the edge orders the two passes but carries no data
        // from `beforePass` to `afterPass` (a write after a read, a
        // previous-frame read before an in-place rebuild). Reachability skips
        // such edges, so the later pass cannot keep the earlier one alive.
        auto tryAddDerivedDependency = [this](std::string_view beforePass, std::string_view afterPass,
                                              const bool orderingOnly = false) -> bool
        {
            if (beforePass == afterPass)
                return false;
            if (!ContainsGraphEntry(beforePass) || !ContainsGraphEntry(afterPass))
            {
                // Intentional miss: passes name future producers (e.g. DLP
                // declares DependsOnPass("SSAOPass") + DependsOnPass("GTAOPass")
                // — only one is active per frame). Only surface this when
                // diagnostics are explicitly enabled so it's available for
                // catching typos during development without spamming
                // production logs.
                if (Levers::RenderGraphDiagnostics())
                {
                    OLO_CORE_WARN("tryAddDerivedDependency: graph entry not found: {} -> {}",
                                  beforePass, afterPass);
                }
                return false;
            }

            if (auto& deps = m_Dependencies[std::string(afterPass)]; std::ranges::find(deps, beforePass) != deps.end())
            {
                // An edge first derived for ordering and later for data is a
                // data edge.
                if (!orderingOnly)
                    m_OrderingOnlyEdges.erase({ std::string(beforePass), std::string(afterPass) });
                return false;
            }

            // Avoid introducing a derived edge that would close a cycle.
            // m_Dependencies stores incoming edges (consumer -> producers),
            // so adding beforePass -> afterPass is illegal if beforePass
            // already transitively depends on afterPass.
            RGTransparentStringSet visited;
            std::vector<std::string> frontier{ std::string(beforePass) };
            while (!frontier.empty())
            {
                std::string current = std::move(frontier.back());
                frontier.pop_back();

                if (!visited.insert(current).second)
                    continue;

                if (current == afterPass)
                {
                    OLO_CORE_WARN("RenderGraph::BuildFrameGraph: skipping derived edge {} -> {} to avoid cycle",
                                  beforePass,
                                  afterPass);
                    return false;
                }

                const auto existingIt = m_Dependencies.find(current);
                if (existingIt == m_Dependencies.end())
                    continue;

                for (const auto& producer : existingIt->second)
                {
                    if (!visited.contains(producer))
                        frontier.push_back(std::string(producer));
                }
            }

            AddExecutionDependency(std::string(beforePass), std::string(afterPass), false);
            if (orderingOnly)
                m_OrderingOnlyEdges.emplace(std::string(beforePass), std::string(afterPass));
            return true;
        };

        auto processGraphNode = [this, &builder, &expandTextureViewAccesses, &appendUniqueAccessDeclaration,
                                 &declaredPassDependenciesByPass, &dependencyAccessesByPass, &tryAddDerivedDependency, &lastWriterByResource,
                                 &liveReadersByResource, &depSubresourceRangesOverlap, &processedNodeNames](RenderGraphNode& node)
        {
            const std::string nodeName(node.GetName());
            if (nodeName.empty())
            {
                OLO_CORE_ERROR("processGraphNode: encountered node with empty name");
                return;
            }

            ++m_LastBuildStats.PassesVisited;

            builder.BeginPass(nodeName);

            // Clear the per-pass primary I/O handles before Setup so each
            // frame starts fresh — previously this lived inside the default
            // Setup() impl, which silently reset state and was a footgun for
            // any derived pass that forgot to chain to base. Doing it here,
            // outside the pass, makes the contract enforced by the graph.
            node.ResetPrimaryHandlesForFrame();

            try
            {
                node.Setup(builder, m_Blackboard);
            }
            catch (const std::exception& e)
            {
                OLO_CORE_ERROR("processGraphNode: exception during setup callback for node '{}': {}",
                               nodeName, e.what());
                return;
            }

            const auto& reads = builder.GetDeclaredReads();
            m_LastBuildStats.DeclaredReads += static_cast<u32>(reads.Num());

            const auto& accesses = builder.GetDeclaredAccesses();
            TArray64<RGAccessDeclaration> dependencyParentReads;
            auto expandedAccesses = expandTextureViewAccesses(accesses, dependencyParentReads);
            m_PassAccessDeclarations[nodeName] = expandedAccesses;
            m_PassSetupAccessDeclarations[nodeName] = accesses;
            auto dependencyAccesses = std::move(expandedAccesses);
            for (const auto& parentRead : dependencyParentReads)
                appendUniqueAccessDeclaration(dependencyAccesses, parentRead);
            dependencyAccessesByPass[nodeName] = dependencyAccesses;

            const auto& feedbacks = builder.GetDeclaredFeedbacks();
            m_PassFeedbackDeclarations[nodeName] = feedbacks;

            m_PassLifetimeExtensions[nodeName] = builder.GetDeclaredLifetimeExtensions();
            if (const auto& outOfBand = builder.GetDeclaredOutOfBandAccesses(); !outOfBand.IsEmpty())
                m_PassOutOfBandDeclarations[nodeName] = outOfBand;
            // The draws this pass declared (#1669): what it binds, into what.
            if (const auto& draws = builder.GetDeclaredDraws(); !draws.IsEmpty())
                m_PassDrawDeclarations[nodeName] = draws;

            const auto& passDependencies = builder.GetDeclaredPassDependencies();
            declaredPassDependenciesByPass[nodeName] = passDependencies;
            for (const auto& beforePass : passDependencies)
            {
                if (beforePass.IsEmpty())
                    continue;

                if (tryAddDerivedDependency(beforePass.ToView(), nodeName))
                    ++m_LastBuildStats.DerivedEdges;
            }

            for (const auto& access : dependencyAccesses)
            {
                if (access.ResourceName.IsEmpty())
                    continue;

                if (!access.IsWrite)
                {
                    if (const auto explicitVersionIt = m_ExplicitVersionProducers.find(access.ResourceName);
                        explicitVersionIt != m_ExplicitVersionProducers.end())
                    {
                        if (explicitVersionIt->second != nodeName &&
                            tryAddDerivedDependency(explicitVersionIt->second.ToView(), nodeName))
                        {
                            ++m_LastBuildStats.DerivedEdges;
                        }
                        continue;
                    }

                    // Recorded before the writer lookup: a read of a resource
                    // no earlier pass wrote (an import, last frame's content)
                    // still has to finish before a later pass overwrites it.
                    //
                    // Under the BASE name too. A renamed version ("X@Tag") is the
                    // same storage as X, so a later WriteNewVersion of X -- whose
                    // own name is "X@Other" -- overwrites what this pass read. Keyed
                    // only by the exact name, that write found no reader: a pass
                    // reading SceneDepth (a view of SceneColor since #1332) was not
                    // ordered before the foliage or groom pass that redraws it.
                    const auto recordReader = [&](const std::string& key)
                    {
                        auto& readers = liveReadersByResource[key];
                        if (std::ranges::none_of(readers, [&](const DepWriterSlot& reader)
                                                 { return reader.PassName == nodeName && reader.Range == access.Range; }))
                        {
                            readers.emplace_back(nodeName, access.Range);
                        }
                    };
                    recordReader(access.ResourceName.ToStdString());
                    if (const auto readBase = GetVersionLookupBaseName(access.ResourceName.ToView()); readBase != access.ResourceName.ToView())
                        recordReader(std::string(readBase));

                    const auto writerIt = lastWriterByResource.find(access.ResourceName);
                    if (writerIt == lastWriterByResource.end())
                        continue;
                    for (const auto& slot : writerIt->second)
                    {
                        if (slot.PassName == nodeName)
                            continue;
                        if (!depSubresourceRangesOverlap(slot.Range, access.Range))
                            continue;
                        if (tryAddDerivedDependency(slot.PassName, nodeName))
                            ++m_LastBuildStats.DerivedEdges;
                    }
                }
                else
                {
                    // Write after read: every earlier reader of an overlapping
                    // range runs first. Ordering only — this writer does not
                    // consume what the reader produced. A renamed version is the
                    // same storage, so the readers of its base name count too
                    // (see the reader record above).
                    const auto orderAfterReaders = [&](std::string_view key)
                    {
                        const auto readersIt = liveReadersByResource.find(key);
                        if (readersIt == liveReadersByResource.end())
                            return;
                        auto& readers = readersIt->second;
                        for (const auto& reader : readers)
                        {
                            if (reader.PassName == nodeName || !depSubresourceRangesOverlap(reader.Range, access.Range))
                                continue;
                            if (tryAddDerivedDependency(reader.PassName, nodeName, true))
                                ++m_LastBuildStats.DerivedEdges;
                        }
                        std::erase_if(readers, [&](const DepWriterSlot& reader)
                                      { return reader.PassName != nodeName && depSubresourceRangesOverlap(reader.Range, access.Range); });
                    };
                    orderAfterReaders(access.ResourceName.ToView());
                    if (const auto writeBase = GetVersionLookupBaseName(access.ResourceName.ToView()); writeBase != access.ResourceName.ToView())
                        orderAfterReaders(writeBase);

                    auto& writerVec = lastWriterByResource[access.ResourceName.ToStdString()];
                    for (const auto& slot : writerVec)
                    {
                        if (slot.PassName == nodeName)
                            continue;
                        if (!depSubresourceRangesOverlap(slot.Range, access.Range))
                            continue;
                        if (tryAddDerivedDependency(slot.PassName, nodeName))
                            ++m_LastBuildStats.DerivedEdges;
                    }

                    bool slotUpdated = false;
                    for (auto& slot : writerVec)
                    {
                        if (slot.PassName == nodeName && depSubresourceRangesOverlap(slot.Range, access.Range))
                        {
                            slot.Range = access.Range;
                            slotUpdated = true;
                            break;
                        }
                    }
                    if (!slotUpdated)
                        writerVec.emplace_back(nodeName, access.Range);

                    // Track the most-recent writer by resource base name so a
                    // subsequent RMW pass's Setup can call
                    // RenderGraph::GetLastWriterPassName(resource) and emit an
                    // explicit DependsOnPass edge without a typed setter.
                    //
                    // When the write is on a versioned variant (`X@tag` from
                    // WriteNewVersion), also update the BASE name's entry so
                    // a downstream RMW pass that calls
                    // DependsOnPreviousWriter("X") picks up the latest
                    // versioned writer — not just the original base-name
                    // writer. Without this, a chain like:
                    //   DeferredLightingPass    writes "SceneColor"
                    //   ForwardOverlayPass      WriteNewVersion("SceneColor")
                    //   ParticlePass            DependsOnPreviousWriter("SceneColor")
                    // resolves ParticlePass's DependsOnPreviousWriter to
                    // DeferredLightingPass (skipping ForwardOverlay), and the
                    // reachability sweep culls ForwardOverlay as "no
                    // downstream reader" whenever the optional read paths in
                    // between are absent.
                    m_LastWriterPassNameByResource[access.ResourceName.ToStdString()] = nodeName;
                    if (const auto baseName = GetVersionLookupBaseName(access.ResourceName.ToView());
                        baseName != access.ResourceName)
                    {
                        m_LastWriterPassNameByResource[std::string(baseName)] = nodeName;

                        // Same fix at the LOCAL Read→Writer derivation level:
                        // when a versioned write happens, also publish the
                        // current pass as a writer of the BASE resource name
                        // so subsequent Reads on the base handle (e.g.
                        // OITResolvePass reading `blackboard.OIT.OITAccum`)
                        // derive a dependency on the versioned writer, not
                        // just the original base writer.
                        //
                        // Without this, the OIT chain in WB-OIT mode is
                        // silently broken: OITPreparePass clears OITAccum
                        // (base), Decal / Particle write versioned siblings,
                        // and OITResolve reads the base — so only
                        // OITPreparePass is in OITResolve's dependency set,
                        // and Decal / Particle are culled as orphans even
                        // though their writes feed the resolve.
                        const auto baseNameStr = std::string(baseName);
                        auto& baseWriterVec = lastWriterByResource[baseNameStr];
                        bool baseSlotPresent = false;
                        for (auto& slot : baseWriterVec)
                        {
                            if (slot.PassName == nodeName)
                            {
                                slot.Range = RGSubresourceRange::Full();
                                baseSlotPresent = true;
                                break;
                            }
                        }
                        if (!baseSlotPresent)
                            baseWriterVec.emplace_back(nodeName, RGSubresourceRange::Full());
                    }
                }
            }

            for (const auto& resourceName : reads)
            {
                if (resourceName.IsEmpty())
                    OLO_CORE_WARN("processGraphNode: node '{}' declared empty-name read (handle mapping failed)", nodeName);
            }

            const auto& writes = builder.GetDeclaredWrites();
            m_LastBuildStats.DeclaredWrites += static_cast<u32>(writes.Num());

            for (const auto& resourceName : writes)
            {
                if (resourceName.IsEmpty())
                    OLO_CORE_WARN("processGraphNode: node '{}' declared empty-name write (handle mapping failed)", nodeName);
            }

            processedNodeNames.push_back(nodeName);
        };

        // Use insertion order as the canonical ordering seed for dependency
        // derivation. Only graph-native nodes contribute per-frame builder
        // declarations here; pass-only entries still participate through their
        // static RenderPass declarations in later reachability/hazard passes.
        {
            OLO_PERF_SCOPE_AUTO("RG::BuildFrameGraph/SetupLoop");
            for (const auto& passName : m_InsertionOrder)
            {
                const auto nodeIt = m_NodeLookup.find(passName);
                if (nodeIt != m_NodeLookup.end() && nodeIt->second)
                    processGraphNode(*nodeIt->second);
            }
        }

        // A later Setup can create a view of an earlier framebuffer writer.
        // Expand physical accesses again with the complete view registry so
        // barrier and lifetime planning see that view's actual producer.
        // Parent reads stay confined to dependency derivation and its replay.
        for (const auto& [passName, accesses] : m_PassSetupAccessDeclarations)
        {
            TArray64<RGAccessDeclaration> dependencyParentReads;
            m_PassAccessDeclarations[passName] = expandTextureViewAccesses(accesses, dependencyParentReads);
        }
        m_ResourceRegistryDirty = true;

        // Out-of-band edges (#1331). A boundary names ONE datum per frame, so
        // every writer precedes every current-frame reader and every
        // previous-frame reader precedes every writer, wherever each pass was
        // registered. Writers are chained in visit order, except that a writer
        // which also reads the previous frame's value (a retained-pyramid
        // consumer that rebuilds it) leads the chain: its read has to come
        // before every other rebuild. Within a boundary the previous-frame
        // edges go in first, so a chain edge that contradicts one is the edge
        // dropped.
        //
        // They go in AFTER the resource edges. A resource edge derived in
        // registration order that contradicts one (two passes writing the
        // same export, registered rebuilder-first) wins the cycle check; the
        // out-of-band rule in ValidateCompiledResourceHazards then reports
        // the contradiction and the ledger reports the stale read at run time.
        // Order the registration, or the resource accesses, to resolve it.
        struct OutOfBandEdge
        {
            FString Before;
            FString After;
            bool OrderingOnly = false;
            FString Boundary;
        };
        const auto collectOutOfBandEdges = [this](const auto& visitOrder)
        {
            struct BoundaryUse
            {
                TArray64<FString> Writers;
                TArray64<FString> Readers;
                TArray64<FString> PreviousFrameReaders;
            };
            std::map<std::string, BoundaryUse, std::less<>> uses; // sorted: the edge order is deterministic
            for (const auto& visited : visitOrder)
            {
                const std::string_view passName = RGStringKey::AsView(visited);
                const auto declarationsIt = m_PassOutOfBandDeclarations.find(passName);
                if (declarationsIt == m_PassOutOfBandDeclarations.end())
                    continue;
                for (const RGOutOfBandDeclaration& declaration : declarationsIt->second)
                {
                    BoundaryUse& use = uses[declaration.Boundary.ToStdString()];
                    switch (declaration.Access)
                    {
                        case RGOutOfBandAccess::Write:
                            use.Writers.Emplace(passName);
                            break;
                        case RGOutOfBandAccess::Read:
                            use.Readers.Emplace(passName);
                            break;
                        case RGOutOfBandAccess::ReadPreviousFrame:
                            use.PreviousFrameReaders.Emplace(passName);
                            break;
                    }
                }
            }

            std::vector<OutOfBandEdge> edges;
            for (auto& [boundary, use] : uses)
            {
                const FString boundaryName(boundary);
                for (const FString& reader : use.PreviousFrameReaders)
                {
                    for (const FString& writer : use.Writers)
                    {
                        if (writer != reader)
                            edges.push_back({ reader, writer, true, boundaryName });
                    }
                }

                std::stable_partition(use.Writers.begin(), use.Writers.end(), [&use](const FString& writer)
                                      { return std::ranges::find(use.PreviousFrameReaders, writer) != use.PreviousFrameReaders.end(); });
                for (i64 i = 1; i < use.Writers.Num(); ++i)
                {
                    // Ordering only, unless the later writer also reads the
                    // current value (read-modify-write), which consumes it.
                    const bool consumes = std::ranges::find(use.Readers, use.Writers[i]) != use.Readers.end();
                    edges.push_back({ use.Writers[i - 1], use.Writers[i], !consumes, boundaryName });
                }

                for (const FString& reader : use.Readers)
                {
                    // A pass that reads what it writes is ordered by the
                    // writer chain, not after itself.
                    if (std::ranges::find(use.Writers, reader) != use.Writers.end())
                        continue;
                    for (const FString& writer : use.Writers)
                        edges.push_back({ writer, reader, false, boundaryName });
                }
            }
            return edges;
        };

        {
            OLO_PERF_SCOPE_AUTO("RG::BuildFrameGraph/OutOfBandEdges");
            for (const OutOfBandEdge& edge : collectOutOfBandEdges(m_InsertionOrder))
            {
                if (tryAddDerivedDependency(edge.Before.ToView(), edge.After.ToView(), edge.OrderingOnly))
                    ++m_LastBuildStats.DerivedEdges;
            }
        }

        auto simulateDerivedDependencies =
            [this, &declaredPassDependenciesByPass, &dependencyAccessesByPass, &depSubresourceRangesOverlap, &collectOutOfBandEdges](const std::vector<std::string>& visitOrder) -> SimulatedDependencyResult
        {
            SimulatedDependencyResult result{};
            result.Dependencies = m_ExplicitDependencies;
            RGTransparentStringMap<std::vector<DepWriterSlot>> simulatedLastWriterByResource;
            RGTransparentStringMap<std::vector<DepWriterSlot>> simulatedLiveReadersByResource;
            simulatedLastWriterByResource.reserve(visitOrder.size() * 4u);
            simulatedLiveReadersByResource.reserve(visitOrder.size() * 4u);

            result.DerivedEdges.reserve(visitOrder.size() * 4u);

            auto tryAddSimulatedDerivedDependency =
                [this, &result](std::string_view beforePass,
                                std::string_view afterPass,
                                const DerivedEdgeOrigin& origin) -> bool
            {
                if (beforePass == afterPass)
                    return false;
                if (!ContainsGraphEntry(beforePass) || !ContainsGraphEntry(afterPass))
                    return false;

                auto& deps = result.Dependencies[std::string(afterPass)];
                if (std::ranges::find(deps, beforePass) != deps.end())
                    return false;

                RGTransparentStringSet visited;
                std::vector<std::string> frontier{ std::string(beforePass) };
                while (!frontier.empty())
                {
                    auto current = std::move(frontier.back());
                    frontier.pop_back();

                    if (!visited.insert(current).second)
                        continue;

                    if (current == afterPass)
                        return false;

                    const auto existingIt = result.Dependencies.find(current);
                    if (existingIt == result.Dependencies.end())
                        continue;

                    for (const auto& producer : existingIt->second)
                    {
                        if (!visited.contains(producer))
                            frontier.push_back(std::string(producer));
                    }
                }

                deps.Add(FString(beforePass));
                result.DerivedEdges.emplace(EdgeKey{ std::string(beforePass), std::string(afterPass) }, origin);
                return true;
            };

            for (const auto& nodeName : visitOrder)
            {
                if (const auto passDependencyIt = declaredPassDependenciesByPass.find(nodeName);
                    passDependencyIt != declaredPassDependenciesByPass.end())
                {
                    for (const auto& beforePass : passDependencyIt->second)
                    {
                        if (beforePass.IsEmpty())
                            continue;

                        tryAddSimulatedDerivedDependency(beforePass.ToView(), nodeName, DerivedEdgeOrigin{ "", true });
                    }
                }

                const auto accessIt = dependencyAccessesByPass.find(nodeName);
                if (accessIt == dependencyAccessesByPass.end())
                    continue;

                for (const auto& access : accessIt->second)
                {
                    if (access.ResourceName.IsEmpty())
                        continue;

                    if (!access.IsWrite)
                    {
                        if (const auto explicitVersionIt = m_ExplicitVersionProducers.find(access.ResourceName);
                            explicitVersionIt != m_ExplicitVersionProducers.end())
                        {
                            if (explicitVersionIt->second != nodeName)
                            {
                                tryAddSimulatedDerivedDependency(explicitVersionIt->second.ToView(),
                                                                 nodeName,
                                                                 DerivedEdgeOrigin{ access.ResourceName.ToStdString(), false });
                            }
                            continue;
                        }

                        // Mirrors the real derivation: a read is a live
                        // reader the next overlapping writer waits for, under
                        // its exact name and its version base name.
                        const auto recordSimulatedReader = [&](const std::string& key)
                        {
                            auto& readers = simulatedLiveReadersByResource[key];
                            if (std::ranges::none_of(readers, [&](const DepWriterSlot& reader)
                                                     { return reader.PassName == nodeName && reader.Range == access.Range; }))
                            {
                                readers.emplace_back(nodeName, access.Range);
                            }
                        };
                        recordSimulatedReader(access.ResourceName.ToStdString());
                        if (const auto readBase = GetVersionLookupBaseName(access.ResourceName.ToView()); readBase != access.ResourceName.ToView())
                            recordSimulatedReader(std::string(readBase));

                        const auto writerIt = simulatedLastWriterByResource.find(access.ResourceName);
                        if (writerIt == simulatedLastWriterByResource.end())
                            continue;

                        for (const auto& slot : writerIt->second)
                        {
                            if (slot.PassName == nodeName)
                                continue;
                            if (!depSubresourceRangesOverlap(slot.Range, access.Range))
                                continue;

                            tryAddSimulatedDerivedDependency(slot.PassName,
                                                             nodeName,
                                                             DerivedEdgeOrigin{ access.ResourceName.ToStdString(), false });
                        }
                    }
                    else
                    {
                        const auto orderAfterSimulatedReaders = [&](std::string_view key)
                        {
                            const auto readersIt = simulatedLiveReadersByResource.find(key);
                            if (readersIt == simulatedLiveReadersByResource.end())
                                return;
                            for (const auto& reader : readersIt->second)
                            {
                                if (reader.PassName == nodeName || !depSubresourceRangesOverlap(reader.Range, access.Range))
                                    continue;
                                tryAddSimulatedDerivedDependency(reader.PassName, nodeName,
                                                                 DerivedEdgeOrigin{ access.ResourceName.ToStdString(), false });
                            }
                            std::erase_if(readersIt->second, [&](const DepWriterSlot& reader)
                                          { return reader.PassName != nodeName && depSubresourceRangesOverlap(reader.Range, access.Range); });
                        };
                        orderAfterSimulatedReaders(access.ResourceName.ToView());
                        if (const auto writeBase = GetVersionLookupBaseName(access.ResourceName.ToView()); writeBase != access.ResourceName.ToView())
                            orderAfterSimulatedReaders(writeBase);

                        auto& writerVec = simulatedLastWriterByResource[access.ResourceName.ToStdString()];
                        for (const auto& slot : writerVec)
                        {
                            if (slot.PassName == nodeName)
                                continue;
                            if (!depSubresourceRangesOverlap(slot.Range, access.Range))
                                continue;

                            tryAddSimulatedDerivedDependency(slot.PassName,
                                                             nodeName,
                                                             DerivedEdgeOrigin{ access.ResourceName.ToStdString(), false });
                        }

                        bool slotUpdated = false;
                        for (auto& slot : writerVec)
                        {
                            if (slot.PassName == nodeName && depSubresourceRangesOverlap(slot.Range, access.Range))
                            {
                                slot.Range = access.Range;
                                slotUpdated = true;
                                break;
                            }
                        }

                        if (!slotUpdated)
                            writerVec.emplace_back(nodeName, access.Range);
                    }
                }
            }

            // Out-of-band edges after the resource edges, in THIS visit
            // order, exactly as the real build adds them (#1331).
            for (const OutOfBandEdge& edge : collectOutOfBandEdges(visitOrder))
            {
                tryAddSimulatedDerivedDependency(edge.Before.ToView(), edge.After.ToView(),
                                                 DerivedEdgeOrigin{ "out-of-band:" + edge.Boundary.ToStdString(), false });
            }

            return result;
        };

        // Registration-order-sensitivity diagnostic. Pure analysis: compares forward vs.
        // reversed-iteration derived dependency results and reports edges that differ.
        // Stripped in Dist; gated behind OLO_RENDERGRAPH_DIAGNOSTICS otherwise so it
        // does not run on the per-frame hot path unless explicitly enabled.
#if !defined(OLO_DIST)
        if (Levers::RenderGraphDiagnostics())
        {
            const auto currentSimulation = simulateDerivedDependencies(processedNodeNames);
            auto reversedProcessedNodeNames = processedNodeNames;
            std::ranges::reverse(reversedProcessedNodeNames);
            const auto reversedSimulation = simulateDerivedDependencies(reversedProcessedNodeNames);

            enum class SimulatedOrderingRelation
            {
                Unordered,
                BeforeAfter,
                AfterBefore,
            };

            const auto hasSimulatedOrdering = [](const RGTransparentStringMap<TArray64<FString>>& dependencies,
                                                 std::string_view beforePass,
                                                 std::string_view afterPass) -> bool
            {
                if (beforePass.empty() || afterPass.empty() || beforePass == afterPass)
                    return false;

                RGTransparentStringSet visited;
                std::vector<std::string> frontier{ std::string(afterPass) };
                while (!frontier.empty())
                {
                    auto current = std::move(frontier.back());
                    frontier.pop_back();

                    if (!visited.insert(current).second)
                        continue;

                    if (current == beforePass)
                        return true;

                    const auto it = dependencies.find(current);
                    if (it == dependencies.end())
                        continue;

                    for (const auto& producer : it->second)
                    {
                        if (!visited.contains(producer))
                            frontier.push_back(std::string(producer));
                    }
                }

                return false;
            };

            const auto getSimulatedOrderingRelation = [&hasSimulatedOrdering](const RGTransparentStringMap<TArray64<FString>>& dependencies,
                                                                              std::string_view passA,
                                                                              std::string_view passB) -> SimulatedOrderingRelation
            {
                const bool aBeforeB = hasSimulatedOrdering(dependencies, passA, passB);
                const bool bBeforeA = hasSimulatedOrdering(dependencies, passB, passA);

                if (aBeforeB && !bBeforeA)
                    return SimulatedOrderingRelation::BeforeAfter;
                if (!aBeforeB && bBeforeA)
                    return SimulatedOrderingRelation::AfterBefore;
                return SimulatedOrderingRelation::Unordered;
            };

            const auto shouldReportBuildDiagnostic =
                [&currentSimulation, &reversedSimulation, &getSimulatedOrderingRelation](const EdgeKey* currentEdge,
                                                                                         const EdgeKey* alternateEdge) -> bool
            {
                const auto* comparisonEdge = currentEdge ? currentEdge : alternateEdge;
                if (!comparisonEdge)
                    return false;

                const auto currentRelation = getSimulatedOrderingRelation(currentSimulation.Dependencies,
                                                                          comparisonEdge->BeforePass,
                                                                          comparisonEdge->AfterPass);
                const auto alternateRelation = getSimulatedOrderingRelation(reversedSimulation.Dependencies,
                                                                            comparisonEdge->BeforePass,
                                                                            comparisonEdge->AfterPass);
                return currentRelation != alternateRelation;
            };

            auto appendBuildDiagnostic =
                [this](const EdgeKey* currentEdge,
                       const DerivedEdgeOrigin* currentOrigin,
                       const EdgeKey* alternateEdge,
                       const DerivedEdgeOrigin* alternateOrigin)
            {
                BuildDiagnostic diagnostic{};
                diagnostic.Kind = BuildDiagnosticKind::RegistrationOrderSensitivity;

                if (currentOrigin && !currentOrigin->ResourceName.empty())
                    diagnostic.Resource = currentOrigin->ResourceName;
                else if (alternateOrigin && !alternateOrigin->ResourceName.empty())
                    diagnostic.Resource = alternateOrigin->ResourceName;
                else
                {
                    // No additional handling required.
                }

                if (currentEdge)
                {
                    diagnostic.CurrentBeforePass = currentEdge->BeforePass;
                    diagnostic.CurrentAfterPass = currentEdge->AfterPass;
                }

                if (alternateEdge)
                {
                    diagnostic.AlternateBeforePass = alternateEdge->BeforePass;
                    diagnostic.AlternateAfterPass = alternateEdge->AfterPass;
                }

                std::string message = "registration order changed derived dependency result";
                if (!diagnostic.Resource.IsEmpty())
                    message += " for resource '" + diagnostic.Resource.ToStdString() + "'";

                if (currentEdge && alternateEdge)
                {
                    message += ": current build derives '" + diagnostic.CurrentBeforePass.ToStdString() + "' -> '" + diagnostic.CurrentAfterPass.ToStdString() +
                               "', reversed visitation derives '" + diagnostic.AlternateBeforePass.ToStdString() + "' -> '" + diagnostic.AlternateAfterPass.ToStdString() + "'";
                }
                else if (currentEdge)
                {
                    message += ": current build derives '" + diagnostic.CurrentBeforePass.ToStdString() + "' -> '" + diagnostic.CurrentAfterPass.ToStdString() +
                               "', reversed visitation derives no matching edge";
                }
                else if (alternateEdge)
                {
                    message += ": current build derives no matching edge, reversed visitation derives '" + diagnostic.AlternateBeforePass.ToStdString() +
                               "' -> '" + diagnostic.AlternateAfterPass.ToStdString() + "'";
                }
                else
                {
                    // No additional handling required.
                }

                diagnostic.Message = std::move(message);
                m_BuildDiagnostics.Add(std::move(diagnostic));
            };

            std::unordered_set<EdgeKey, EdgeKeyHasher> consumedReversedEdges;
            for (const auto& [edge, origin] : currentSimulation.DerivedEdges)
            {
                if (reversedSimulation.DerivedEdges.contains(edge))
                    continue;

                const EdgeKey oppositeEdge{ edge.AfterPass, edge.BeforePass };
                if (const auto oppositeIt = reversedSimulation.DerivedEdges.find(oppositeEdge);
                    oppositeIt != reversedSimulation.DerivedEdges.end())
                {
                    if (!shouldReportBuildDiagnostic(&edge, &oppositeEdge))
                        continue;

                    appendBuildDiagnostic(&edge, &origin, &oppositeEdge, &oppositeIt->second);
                    consumedReversedEdges.insert(oppositeEdge);
                    continue;
                }

                if (!shouldReportBuildDiagnostic(&edge, nullptr))
                    continue;

                appendBuildDiagnostic(&edge, &origin, nullptr, nullptr);
            }

            for (const auto& [edge, origin] : reversedSimulation.DerivedEdges)
            {
                if (currentSimulation.DerivedEdges.contains(edge) || consumedReversedEdges.contains(edge))
                    continue;

                if (!shouldReportBuildDiagnostic(nullptr, &edge))
                    continue;

                appendBuildDiagnostic(nullptr, nullptr, &edge, &origin);
            }

            std::ranges::sort(m_BuildDiagnostics,
                              [](const BuildDiagnostic& lhs, const BuildDiagnostic& rhs)
                              {
                                  if (lhs.Resource != rhs.Resource)
                                      return lhs.Resource < rhs.Resource;
                                  if (lhs.CurrentBeforePass != rhs.CurrentBeforePass)
                                      return lhs.CurrentBeforePass < rhs.CurrentBeforePass;
                                  if (lhs.CurrentAfterPass != rhs.CurrentAfterPass)
                                      return lhs.CurrentAfterPass < rhs.CurrentAfterPass;
                                  if (lhs.AlternateBeforePass != rhs.AlternateBeforePass)
                                      return lhs.AlternateBeforePass < rhs.AlternateBeforePass;
                                  if (lhs.AlternateAfterPass != rhs.AlternateAfterPass)
                                      return lhs.AlternateAfterPass < rhs.AlternateAfterPass;
                                  return lhs.Message < rhs.Message;
                              });

            m_LastBuildStats.OrderSensitiveResults = static_cast<u32>(m_BuildDiagnostics.Num());

            if (m_BuildDiagnostics.IsEmpty())
            {
                m_LastLoggedBuildDiagnosticDigest.Reset();
            }
            else
            {
                std::string buildDiagnosticDigest;
                for (const auto& diagnostic : m_BuildDiagnostics)
                {
                    if (!buildDiagnosticDigest.empty())
                        buildDiagnosticDigest += ';';
                    buildDiagnosticDigest += diagnostic.Message.ToView();
                }

                if (buildDiagnosticDigest != m_LastLoggedBuildDiagnosticDigest)
                {
                    OLO_CORE_WARN("RenderGraph::BuildFrameGraph: registration order changed the derived dependency result ({} diagnostics)",
                                  m_BuildDiagnostics.Num());
                    for (const auto& diagnostic : m_BuildDiagnostics)
                        OLO_CORE_WARN("RenderGraph::BuildFrameGraph: {}", diagnostic.Message.ToView());

                    m_LastLoggedBuildDiagnosticDigest = std::move(buildDiagnosticDigest);
                }
            }
        } // end if (Levers::RenderGraphDiagnostics())
#endif // !defined(OLO_DIST)

        {
            OLO_PERF_SCOPE_AUTO("RG::BuildFrameGraph/UpdateDependencyGraph");
            if (m_DependencyGraphDirty && !UpdateDependencyGraph())
            {
                OLO_CORE_ERROR("RenderGraph::BuildFrameGraph: dependency graph rebuild failed (cycle)");
                return;
            }

            if (m_DependencyGraphDirty)
            {
                ResolveFinalPass();
                m_DependencyGraphDirty = false;
            }
        }

        {
            OLO_PERF_SCOPE_AUTO("RG::BuildFrameGraph/ComputeReachability");
            ComputeReachability();
        }
        RefreshTemporalHistoryContracts();
        {
            OLO_PERF_SCOPE_AUTO("RG::BuildFrameGraph/ComputeBarrierPlan");
            ComputeBarrierPlan();
        }
        {
            OLO_PERF_SCOPE_AUTO("RG::BuildFrameGraph/RebuildTransientPlan");
            RebuildTransientPlan();
        }

        // Cache the submission plan after barrier planning so
        // Execute() can walk the pre-built IR without re-deriving it.
        {
            OLO_PERF_SCOPE_AUTO("RG::BuildFrameGraph/GetSubmissionPlan");
            const bool sequentialSubmissionPlan = Levers::RenderGraphSequential();
            m_CachedSubmissionPlan = BuildSubmissionPlan(sequentialSubmissionPlan);
            m_CachedSubmissionPlanSequential = sequentialSubmissionPlan;
        }
        LogSubmissionPlanIfChanged();

        ++m_BuildCacheCounters.Compiles;

        // Cache the fingerprint of this successful build so subsequent calls
        // with the same caller-supplied fingerprint can short-circuit the
        // whole function.
        if (cacheFingerprint != 0u)
        {
            m_LastBuildFrameGraphFingerprint = cacheFingerprint;
            m_HasValidBuildFrameGraphCache = true;
        }
        else
        {
            m_HasValidBuildFrameGraphCache = false;
        }
    }

    // -------------------------------------------------------------------
    // Compiled-plan digest (issue #1333)
    // -------------------------------------------------------------------

    u64 RenderGraph::ComputeCompiledPlanDigest(std::vector<PlanDigestEntry>* entries) const
    {
        OLO_PROFILE_FUNCTION();

        std::vector<PlanDigestEntry> localEntries;
        std::vector<PlanDigestEntry>& out = entries ? *entries : localEntries;
        out.clear();

        const auto addRange = [](RGDeclarationKey& key, const RGSubresourceRange& range)
        {
            key.Add(range.BaseMip);
            key.Add(range.MipCount);
            key.Add(range.BaseLayer);
            key.Add(range.LayerCount);
            key.Add(range.BaseSlice);
            key.Add(range.SliceCount);
        };
        const auto addDesc = [](RGDeclarationKey& key, const RGResourceDesc& desc)
        {
            key.Add(desc.Kind);
            key.Add(desc.Format);
            key.Add(desc.Queue);
            key.Add(desc.Width);
            key.Add(desc.Height);
            key.Add(desc.DepthOrLayers);
            key.Add(desc.MipLevels);
            key.Add(desc.Samples);
            key.Add(static_cast<u64>(desc.Attachments.Num()));
            for (const RGResourceFormat attachment : desc.Attachments)
                key.Add(attachment);
            key.Add(desc.Imported);
            key.Add(desc.IsPlaceholder);
        };
        const auto isExternallyBacked = [this](const std::unordered_set<u32>& names, std::string_view name)
        {
            const u32 nameId = m_ResourceNames.Find(name);
            return nameId != 0u && names.contains(nameId);
        };

        // Passes: what each declared, where it runs, and whether it survived
        // culling. Declarations are sorted, so the digest describes WHAT was
        // declared rather than the order Setup() happened to declare it in.
        std::unordered_map<std::string_view, u32> executionIndex;
        executionIndex.reserve(static_cast<sizet>(m_ExecutionOrder.Num()));
        for (u32 i = 0; i < static_cast<u32>(m_ExecutionOrder.Num()); ++i)
            executionIndex.emplace(m_ExecutionOrder[i].ToView(), i);
        std::unordered_set<std::string_view> culled;
        for (const FString& name : m_CulledPasses)
            culled.insert(name.ToView());

        for (const FString& passName : m_InsertionOrder)
        {
            const std::string_view name = passName.ToView();
            RGDeclarationKey key;
            const auto indexIt = executionIndex.find(name);
            key.Add(indexIt != executionIndex.end() ? indexIt->second : ~0u);
            key.Add(culled.contains(name));

            if (const auto accessIt = m_PassAccessDeclarations.find(name); accessIt != m_PassAccessDeclarations.end())
            {
                std::vector<const RGAccessDeclaration*> accesses;
                accesses.reserve(static_cast<sizet>(accessIt->second.Num()));
                for (const RGAccessDeclaration& access : accessIt->second)
                    accesses.push_back(&access);
                std::ranges::sort(accesses, [](const RGAccessDeclaration* a, const RGAccessDeclaration* b)
                                  { return std::tuple(a->ResourceName.ToView(), a->IsWrite, a->ReadUsage, a->WriteUsage,
                                                      a->Range.BaseMip, a->Range.BaseLayer, a->Range.BaseSlice) <
                                           std::tuple(b->ResourceName.ToView(), b->IsWrite, b->ReadUsage, b->WriteUsage,
                                                      b->Range.BaseMip, b->Range.BaseLayer, b->Range.BaseSlice); });
                key.Add(static_cast<u64>(accesses.size()));
                for (const RGAccessDeclaration* access : accesses)
                {
                    key.Add(access->ResourceName.ToView());
                    key.Add(access->IsWrite);
                    key.Add(access->ReadUsage);
                    key.Add(access->WriteUsage);
                    addRange(key, access->Range);
                }
            }
            if (const auto feedbackIt = m_PassFeedbackDeclarations.find(name); feedbackIt != m_PassFeedbackDeclarations.end())
            {
                TArray64<const RGFeedbackDeclaration*> feedbacks;
                for (const RGFeedbackDeclaration& feedback : feedbackIt->second)
                    feedbacks.Add(&feedback);
                const auto feedbackKey = [](const RGFeedbackDeclaration* feedback)
                {
                    return std::tuple(feedback->ResourceName.ToView(), feedback->ReadUsage,
                                      feedback->Range.BaseMip, feedback->Range.MipCount,
                                      feedback->Range.BaseLayer, feedback->Range.LayerCount,
                                      feedback->Range.BaseSlice, feedback->Range.SliceCount);
                };
                std::ranges::sort(feedbacks, [&](const auto* lhs, const auto* rhs)
                                  { return feedbackKey(lhs) < feedbackKey(rhs); });
                key.Add(static_cast<u64>(feedbacks.Num()));
                for (const auto* feedback : feedbacks)
                {
                    key.Add(feedback->ResourceName.ToView());
                    key.Add(feedback->ReadUsage.has_value());
                    if (feedback->ReadUsage)
                        key.Add(*feedback->ReadUsage);
                    addRange(key, feedback->Range);
                }
            }
            if (const auto dependencyIt = m_Dependencies.find(name); dependencyIt != m_Dependencies.end())
            {
                std::vector<std::string_view> dependencies;
                for (const FString& dependency : dependencyIt->second)
                    dependencies.push_back(dependency.ToView());
                std::ranges::sort(dependencies);
                key.Add(static_cast<u64>(dependencies.size()));
                for (const std::string_view dependency : dependencies)
                    key.Add(dependency);
            }
            if (const auto outOfBandIt = m_PassOutOfBandDeclarations.find(name); outOfBandIt != m_PassOutOfBandDeclarations.end())
            {
                std::vector<std::pair<std::string_view, RGOutOfBandAccess>> declarations;
                for (const RGOutOfBandDeclaration& declaration : outOfBandIt->second)
                    declarations.emplace_back(declaration.Boundary.ToView(), declaration.Access);
                std::ranges::sort(declarations);
                key.Add(static_cast<u64>(declarations.size()));
                for (const auto& [boundary, access] : declarations)
                {
                    key.Add(boundary);
                    key.Add(access);
                }
            }
            out.push_back({ std::string("pass:").append(name), key.Get() });
        }

        // Resources: the descriptor each was declared or imported with and,
        // for anything not backed by the transient pool, the identity it is
        // bound to. Pool-backed transients are deliberately NOT hashed by
        // physical identity: the pool hands out a different object from one
        // frame to the next without the plan changing.
        std::vector<std::string_view> resourceNames;
        resourceNames.reserve(m_TransientResourceDescs.size() + m_ImportedResources.size());
        for (const auto& [name, desc] : m_TransientResourceDescs)
            resourceNames.emplace_back(name);
        for (const auto& [name, desc] : m_ImportedResources)
        {
            if (!m_TransientResourceDescs.contains(name))
                resourceNames.emplace_back(name);
        }
        std::ranges::sort(resourceNames);

        for (const std::string_view name : resourceNames)
        {
            RGDeclarationKey key;
            const auto transientIt = m_TransientResourceDescs.find(name);
            const auto importedIt = m_ImportedResources.find(name);
            key.Add(transientIt != m_TransientResourceDescs.end());
            if (transientIt != m_TransientResourceDescs.end())
                addDesc(key, transientIt->second);
            key.Add(importedIt != m_ImportedResources.end());
            if (importedIt != m_ImportedResources.end())
                addDesc(key, importedIt->second);

            const bool importedOrBacked = importedIt != m_ImportedResources.end() ||
                                          isExternallyBacked(m_ExternallyBackedTransientTextures, name) ||
                                          isExternallyBacked(m_ExternallyBackedTransientFramebuffers, name);
            if (importedOrBacked)
            {
                if (const auto textureIt = m_TextureHandlesByName.find(name);
                    textureIt != m_TextureHandlesByName.end() &&
                    textureIt->second.Index < static_cast<u32>(m_TextureHandleSlots.Num()) &&
                    m_TextureHandleSlots[textureIt->second.Index].Alive &&
                    textureIt->second.Index < static_cast<u32>(m_PhysicalTextures.Num()))
                {
                    const PhysicalTexture& physical = m_PhysicalTextures[textureIt->second.Index];
                    key.Add(physical.TextureID);
                    key.Add(physical.Handle);
                    key.Add(physical.IsHistory);
                }
                if (const auto framebufferIt = m_FramebufferHandlesByName.find(name);
                    framebufferIt != m_FramebufferHandlesByName.end() &&
                    framebufferIt->second.Index < static_cast<u32>(m_FramebufferHandleSlots.Num()) &&
                    m_FramebufferHandleSlots[framebufferIt->second.Index].Alive &&
                    framebufferIt->second.Index < static_cast<u32>(m_PhysicalFramebuffers.Num()))
                {
                    // By the attachments' identities, not the object's address: an
                    // address can be reused by a recreated framebuffer, which is
                    // the reissued-name hole of #691 in another currency.
                    const Ref<Framebuffer>& framebuffer = m_PhysicalFramebuffers[framebufferIt->second.Index].FB;
                    key.Add(static_cast<bool>(framebuffer));
                    if (framebuffer)
                    {
                        const auto& spec = framebuffer->GetSpecification();
                        key.Add(spec.Width);
                        key.Add(spec.Height);
                        u32 colorAttachments = 0;
                        bool hasDepth = false;
                        for (const auto& attachment : spec.Attachments.Attachments)
                        {
                            const bool isDepth = attachment.TextureFormat == FramebufferTextureFormat::DEPTH24STENCIL8 ||
                                                 attachment.TextureFormat == FramebufferTextureFormat::DEPTH_COMPONENT32F;
                            hasDepth = hasDepth || isDepth;
                            if (!isDepth && attachment.TextureFormat != FramebufferTextureFormat::None)
                                ++colorAttachments;
                        }
                        for (u32 attachment = 0; attachment < colorAttachments; ++attachment)
                            key.Add(framebuffer->GetColorAttachmentHandle(attachment));
                        if (hasDepth)
                            key.Add(framebuffer->GetDepthAttachmentHandle());
                    }
                }
            }
            if (const auto sinkIt = m_HistoryTextureSinks.find(name); sinkIt != m_HistoryTextureSinks.end())
            {
                key.Add(sinkIt->second.Texture);
                key.Add(sinkIt->second.Width);
                key.Add(sinkIt->second.Height);
            }
            out.push_back({ std::string("resource:").append(name), key.Get() });
        }

        // Views: what each view name is linked to. A pass's access records the
        // view name and range only, so without this a stable view name bound to
        // a different parent, attachment, mip or layer would digest the same.
        {
            std::vector<std::string_view> viewNames;
            viewNames.reserve(m_TextureViewDefinitions.size());
            for (const auto& [name, view] : m_TextureViewDefinitions)
                viewNames.emplace_back(name);
            std::ranges::sort(viewNames);
            for (const std::string_view name : viewNames)
            {
                const TextureViewDefinition& view = m_TextureViewDefinitions.find(name)->second;
                RGDeclarationKey key;
                key.Add(view.ParentResource.ToView());
                key.Add(view.BackingResource.ToView());
                key.Add(view.Kind);
                key.Add(view.AttachmentIndex);
                addRange(key, view.ParentRange);
                out.push_back({ std::string("view:").append(name), key.Get() });
            }
        }

        {
            std::vector<const TemporalHistoryContract*> contracts;
            contracts.reserve(static_cast<sizet>(m_TemporalHistoryContracts.Num()));
            for (const TemporalHistoryContract& contract : m_TemporalHistoryContracts)
                contracts.push_back(&contract);
            std::ranges::sort(contracts, [](const TemporalHistoryContract* a, const TemporalHistoryContract* b)
                              { return std::tuple(a->HistoryResource.ToView(), a->SourceResource.ToView(), a->ColorAttachmentIndex) <
                                       std::tuple(b->HistoryResource.ToView(), b->SourceResource.ToView(), b->ColorAttachmentIndex); });
            RGDeclarationKey key;
            key.Add(static_cast<u64>(contracts.size()));
            for (const TemporalHistoryContract* contract : contracts)
            {
                key.Add(contract->HistoryResource.ToView());
                key.Add(contract->SourceResource.ToView());
                key.Add(contract->Kind);
                key.Add(contract->ColorAttachmentIndex);
                key.Add(contract->HistoryImported);
                key.Add(contract->SourceReachable);
            }
            out.push_back({ "history-contracts", key.Get() });
        }

        {
            std::vector<std::string_view> epilogueReads;
            for (const FrameEpilogueRead& read : m_FrameEpilogueReads)
                epilogueReads.push_back(read.Resource.ToView());
            std::ranges::sort(epilogueReads);
            RGDeclarationKey key;
            key.Add(static_cast<u64>(epilogueReads.size()));
            for (const std::string_view read : epilogueReads)
                key.Add(read);
            out.push_back({ "frame-epilogue-reads", key.Get() });
        }

        std::ranges::sort(out, {}, &PlanDigestEntry::Label);
        RGDeclarationKey total;
        for (const PlanDigestEntry& entry : out)
        {
            total.Add(std::string_view(entry.Label));
            total.Add(entry.Digest);
        }
        return total.Get();
    }

} // namespace OloEngine
