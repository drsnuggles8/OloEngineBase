#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Passes/GroomRenderPass.h"

#include "OloEngine/Groom/GroomPreparationDecision.h"

#include "OloEngine/Renderer/IndexBuffer.h"
#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/Debug/RendererMemoryReport.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/Texture3D.h"
#include "OloEngine/Renderer/VertexArray.h"
#include "OloEngine/Renderer/VertexBuffer.h"
#include "OloEngine/Renderer/UniformBuffer.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <bit>
#include <cstdint>

namespace OloEngine
{
    GroomRenderPass::~GroomRenderPass()
    {
        OnReset();
    }

    namespace
    {
        [[nodiscard]] u64 StreamingGeometryKey(const GroomStrandRequest& request)
        {
            // Namespace this consumer's charge and include held CPU identities:
            // a hot reload under the same handle cannot reuse an old preparation.
            u64 key = 0x125747524f4f4dull;
            const auto mix = [&key](u64 value)
            { key = (key ^ value) * 1099511628211ull; };
            mix(static_cast<u64>(request.Handle));
            mix(reinterpret_cast<uintptr_t>(request.Groom.Raw()));
            mix(reinterpret_cast<uintptr_t>(request.Binding.Raw()));
            mix(reinterpret_cast<uintptr_t>(request.LodLevel));
            mix(request.Build.CoatDigest);
            mix(request.Build.MaxStrands);
            mix(request.Build.MaxSegments);
            mix(request.Build.GuidesOnly ? 1u : 0u);
            mix(std::bit_cast<u32>(request.Build.MaxWidthCompensation));
            mix(std::to_underlying(request.Lod.Representation));
            return key;
        }
    } // namespace

    void GroomRenderPass::BeginStreamingFrame(u64 frame, bool enabled, u32 fallbackStrands)
    {
        if (frame == m_StreamingFrame && m_StreamingEnabled == enabled)
        {
            return;
        }
        m_StreamingFrame = frame;
        m_StreamingEnabled = enabled;
        m_StreamingFallbackStrands = std::clamp(fallbackStrands, 1u, 65536u);
        ++m_RestResolveTick;
        m_RestIntegrationsGranted.clear();
        m_RestUploadBudgetLeft = kRestUploadBytesPerFrame;
        m_RestPreparationStats.CoatsOnPreviousTier = 0;
        m_RestPreparationStats.Started = 0;
        m_RestPreparationStats.Published = 0;
        m_RestPreparationStats.BuiltInline = 0;
        m_RestPreparationStats.UploadedBytes = 0;
        m_RestPreparationStats.UploadMicroseconds = 0;
        m_RestPreparationStats.CoatsOnPreviousVolume = 0;
        m_RestPreparationStats.CoatVolumesStarted = 0;
        m_RestPreparationStats.CoatVolumesPublished = 0;
        m_CoatInstallsThisFrame = 0;
        const u64 cancelled = m_StreamingStats.Cancelled;
        const u64 evictions = m_StreamingStats.Evictions;
        m_StreamingStats = {};
        m_StreamingStats.Cancelled = cancelled;
        m_StreamingStats.Evictions = evictions;
        m_StreamingBaseAssets.clear();
        m_StreamingBaseBindings.clear();
        m_StreamingLoads.ReapAbandoned();
        TArray<FCompletedRepresentationLoad> completed;
        m_StreamingLoads.RetrieveCompleted(completed);
        for (auto& result : completed)
        {
            // A rest stream prepared for a coat's next tier (#1839). The load
            // key is the rest key XOR a constant, so the same XOR undoes it.
            if (const auto preparation = m_RestPreparations.find(RestPreparationLoadKey(result.Key));
                preparation != m_RestPreparations.end())
            {
                if (result.Payload)
                {
                    preparation->second.Prepared = result.Payload.As<FPreparedGroomGeometry>();
                    result.Payload = nullptr;
                    preparation->second.StagingTicket = result.StagingTicket;
                }
                else
                {
                    // Said, and built the old way: the coat is not left on its
                    // last tier for good.
                    preparation->second.Failed = true;
                    ++m_RestPreparationStats.Failed;
                    OLO_CORE_WARN("GroomRenderPass: the worker could not prepare a bound coat's REST strand "
                                  "geometry ({} strands); it is built on the main thread instead",
                                  preparation->second.Settings.MaxStrands);
                }
                continue;
            }
            // A coat's rest volume for its next tier (#1895), the same way.
            if (const auto coat = m_CoatPreparations.find(CoatPreparationLoadKey(result.Key));
                coat != m_CoatPreparations.end())
            {
                if (result.Payload)
                {
                    coat->second.Prepared = result.Payload.As<FPreparedCoatVolume>();
                    result.Payload = nullptr;
                    coat->second.StagingTicket = result.StagingTicket;
                }
                else
                {
                    // Nothing to bake, or the worker failed: said, and baked
                    // the old way, so the coat does not keep its last tier's
                    // volume for good.
                    coat->second.Failed = true;
                    ++m_RestPreparationStats.CoatVolumesFailed;
                    m_StreamingLoads.ReleaseStaging(result.StagingTicket);
                    OLO_CORE_WARN("GroomRenderPass: the worker could not bake a coat's rest volume for its next "
                                  "tier; it is baked on the main thread instead");
                }
                continue;
            }
            if (auto found = m_StreamingDetails.find(result.Key); found != m_StreamingDetails.end() && result.Payload)
            {
                found->second.Prepared = result.Payload.As<FPreparedGroomGeometry>();
                result.Payload = nullptr;
                found->second.StagingTicket = result.StagingTicket;
                found->second.Descriptor = result.Descriptor;
                // Charge the actual emitted buffers, including the caster's
                // second index order; predictions only bound worker staging.
                const auto& stats = found->second.Prepared->Stats;
                found->second.RootCount = found->second.Binding
                                              ? static_cast<u32>(found->second.Prepared->RootCurves.Num())
                                              : stats.StrandsSelected;
                found->second.Descriptor.UploadBytes = stats.VertexBytes + stats.IndexBytes * 2u;
                // Three immutable buffers: retain alignment headroom in the
                // admission envelope, then reconcile against tracked backing.
                found->second.Descriptor.GpuBytes = found->second.Descriptor.UploadBytes + 3u * 65536u;
            }
            else
            {
                // An orphan completion still owns its prepared output here.
                // Drop that last reference before reopening the staging allowance.
                result.Payload = nullptr;
                m_StreamingLoads.ReleaseStaging(result.StagingTicket);
            }
        }
    }

    void GroomRenderPass::ReleaseStreamingStaging()
    {
        m_StreamingLoads.CancelAll();
        ReleaseRestPreparations();
        // A payload already retrieved is held by its entry. An entry left
        // without one requests it again if a later scene wants the same detail.
        for (auto& [key, entry] : m_StreamingDetails)
        {
            if (entry.StagingTicket == 0)
                continue;
            entry.Prepared = nullptr;
            m_StreamingLoads.ReleaseStaging(std::exchange(entry.StagingTicket, 0u));
        }
    }

    void GroomRenderPass::ResolveStreamingRequest(GroomStrandRequest& request)
    {
        if (!m_StreamingEnabled)
        {
            ResolveRestPreparation(request);
            return;
        }
        if (!request.Groom)
        {
            return;
        }
        request.StreamingEnabled = true;
        request.StreamingRequestedRepresentation = request.Lod.Representation;
        request.StreamingRequestedStrands = request.Build.MaxStrands;
        // Per groom: a fading coat's outgoing copy (#1612) is not another one.
        if (!request.IsCrossFadeSecondary())
        {
            ++m_StreamingStats.Requested;
        }
        if (m_StreamingBaseAssets.emplace(request.Groom.Raw(), request.Groom).second)
        {
            m_StreamingStats.BaseCpuBytes += request.Groom->GetCpuMemoryBytes();
        }
        if (request.Binding && m_StreamingBaseBindings.emplace(request.Binding.Raw(), request.Binding).second)
        {
            m_StreamingStats.BaseCpuBytes += request.Binding->GetCpuMemoryBytes();
        }
        const u64 desiredKey = StreamingGeometryKey(request);
        GroomStrandRequest floor = request;
        ApplyGroomStreamingFloor(floor, m_StreamingFallbackStrands);
        const u64 floorKey = StreamingGeometryKey(floor);
        const bool desiredIsFloor = desiredKey == floorKey;
        auto& budget = RepresentationStreaming::Get();

        bool detail = false;
        if (!desiredIsFloor && (!request.Binding || m_GpuDeformation))
        {
            auto& entry = m_StreamingDetails[desiredKey];
            entry.Groom = request.Groom;
            entry.Binding = request.Binding;
            entry.LastWanted = m_StreamingFrame;
            const bool pressure = budget.IsUnderPressure();
            auto resident = entry.Descriptor;
            resident.UploadBytes = 0;
            if (entry.Admitted && budget.IsResident(desiredKey) && !pressure)
            {
                detail = true;
            }
            else if (entry.Prepared && budget.TryAdmit(desiredKey, resident))
            {
                entry.Admitted = true;
                detail = true;
            }
            else
            {
                auto queued = ERepresentationRequestResult::AlreadyPending;
                if (!entry.Prepared && !entry.Admitted && !m_StreamingLoads.IsPending(desiredKey) &&
                    !m_StreamingLoads.HasFailed(desiredKey))
                {
                    entry.Descriptor = DescribeGroomGeometry(request);
                    const Ref<GroomAsset> groom = request.Groom;
                    const Ref<GroomBindingAsset> binding = request.Binding;
                    const GroomLodLevel* level = request.LodLevel;
                    const auto build = request.Build;
                    const auto coat = request.Coat;
                    const Ref<GroomGuideInfluenceTable> influence = request.Influence;
                    queued = m_StreamingLoads.Request(desiredKey, entry.Descriptor, [groom, binding, level, build, coat, influence]()
                                                      { return PrepareGroomGeometry(groom, binding, level, build, coat, influence).As<FRepresentationPayload>(); });
                }
                request.StreamingPending = m_StreamingLoads.IsPending(desiredKey);
                const auto budgetStats = budget.GetStats();
                // A preparation larger than the whole staging budget is refused
                // every frame for good: the coat stays on its floor however
                // close it comes. Say so once, with the numbers to size it by.
                if (const auto cpu = entry.Descriptor.CpuBytes.GetBytes();
                    queued == ERepresentationRequestResult::StagingBudget && !entry.WarnedNeverFits && cpu &&
                    budgetStats.MaxStagingCpuBytes != 0 && *cpu > budgetStats.MaxStagingCpuBytes)
                {
                    entry.WarnedNeverFits = true;
                    OLO_CORE_WARN("GroomRenderPass: a groom's {} tier ({} strands) needs {} MiB to prepare, more than "
                                  "the whole {} MiB representation staging budget: it is never streamed in and the "
                                  "coat stays on its fallback. Raise StreamingSettings.RepresentationStagingMegabytes.",
                                  request.Lod.Representation == GroomRepresentation::Card ? "card" : "strand",
                                  request.Build.MaxStrands, (*cpu + (1u << 20u) - 1u) >> 20u,
                                  budgetStats.MaxStagingCpuBytes >> 20u);
                }
                const u64 capacity = budgetStats.MaxResidentGpuBytes;
                const u64 added = entry.Admitted && budget.IsResident(desiredKey) ? 0u : entry.Descriptor.GpuBytes;
                // Subtract only after each term fits: a huge deferred-retirement
                // snapshot cannot wrap a projected sum and masquerade as upload pressure.
                const bool residentDenied = capacity != 0 &&
                                            (budgetStats.RetiringGpuBytes > capacity ||
                                             budgetStats.OptionalResidentGpuBytes > capacity - budgetStats.RetiringGpuBytes ||
                                             added > capacity - budgetStats.RetiringGpuBytes - budgetStats.OptionalResidentGpuBytes);
                request.StreamingFallback = request.StreamingPending                                ? EGroomStreamingFallback::Pending
                                            : m_StreamingLoads.HasFailed(desiredKey)                ? EGroomStreamingFallback::PreparationFailed
                                            : queued == ERepresentationRequestResult::StagingBudget ? EGroomStreamingFallback::StagingBudget
                                            : residentDenied                                        ? EGroomStreamingFallback::ResidentBudget
                                                                                                    : EGroomStreamingFallback::UploadBudget;
                m_StreamingStats.Pending += request.StreamingPending ? 1u : 0u;
            }
        }
        else if (!desiredIsFloor)
        {
            request.StreamingFallback = EGroomStreamingFallback::CpuDeformationReference;
        }
        if (detail)
        {
            auto& entry = m_StreamingDetails.at(desiredKey);
            if (!entry.Integrated &&
                (entry.UploadAdmittedFrame != m_StreamingFrame || entry.UploadAdmittedTick != m_CacheTick))
            {
                // Entity admission can defer integration after shared capacity
                // was admitted. Until the immutable buffers exist, reserve their
                // transfer in the frame that may actually construct them.
                auto transfer = entry.Descriptor;
                transfer.GpuBytes = 0;
                const u64 uploadKey = desiredKey ^ 0x1257534841524544ull;
                if (budget.TryAdmit(uploadKey, transfer))
                {
                    budget.Release(uploadKey);
                    entry.UploadAdmittedFrame = m_StreamingFrame;
                    entry.UploadAdmittedTick = m_CacheTick;
                }
                else
                {
                    detail = false;
                    request.StreamingFallback = EGroomStreamingFallback::UploadBudget;
                    // The buffers are built whole in one frame: a tier larger
                    // than a frame's whole upload allowance is never built.
                    const u64 cap = budget.GetStats().MaxUploadBytesPerFrame;
                    if (!entry.WarnedNeverFits && cap != 0 && transfer.UploadBytes > cap)
                    {
                        entry.WarnedNeverFits = true;
                        OLO_CORE_WARN("GroomRenderPass: a groom's {} tier ({} strands) uploads {} MiB at once, more "
                                      "than the whole {} MiB a frame may upload: it is never streamed in and the "
                                      "coat stays on its fallback. Raise "
                                      "StreamingSettings.RepresentationUploadMegabytesPerFrame.",
                                      request.Lod.Representation == GroomRepresentation::Card ? "card" : "strand",
                                      request.Build.MaxStrands, (transfer.UploadBytes + (1u << 20u) - 1u) >> 20u,
                                      cap >> 20u);
                    }
                }
            }
        }
        if (detail && !AdmitStreamingEntity(request, desiredKey, false))
        {
            detail = false;
        }
        if (detail)
        {
            request.StreamingKey = desiredKey;
            ++m_StreamingStats.DetailDraws;
        }
        else
        {
            const auto reason = request.StreamingFallback;
            const bool pending = request.StreamingPending;
            request = std::move(floor);
            request.StreamingKey = floorKey;
            request.StreamingFallback = reason;
            request.StreamingPending = pending;
            (void)AdmitStreamingEntity(request, floorKey, true);
            auto& entry = m_StreamingDetails[floorKey];
            entry.Groom = request.Groom;
            entry.Binding = request.Binding;
            entry.Floor = true;
            entry.LastWanted = m_StreamingFrame;
            if (!entry.Admitted)
            {
                entry.Descriptor = DescribeGroomGeometry(request);
                entry.Admitted = budget.TryAdmit(floorKey, entry.Descriptor, true);
            }
            ++m_StreamingStats.FallbackDraws;
            m_StreamingStats.LastFallback = reason;
        }
    }

    bool GroomRenderPass::AdmitStreamingEntity(GroomStrandRequest& request, u64 streamKey, bool floor)
    {
        if (!request.Binding || !m_GpuDeformation)
        {
            return true;
        }
        const u64 key = (streamKey ^ (static_cast<u64>(static_cast<u32>(request.EntityID)) << 32u) ^
                         0x12574445464f524dull) *
                        1099511628211ull;
        auto& entry = m_StreamingDetails[key];
        entry.Groom = request.Groom;
        entry.Binding = request.Binding;
        entry.EntityState = true;
        entry.Floor = floor;
        entry.LastWanted = m_StreamingFrame;
        u32 roots = std::min(request.Build.MaxStrands, request.BuildSource().Curves.GetCurveCount());
        if (const auto shared = m_StreamingDetails.find(streamKey);
            shared != m_StreamingDetails.end() && shared->second.RootCount != 0)
        {
            roots = shared->second.RootCount;
        }
        const auto layout = GroomDeformBufferLayout::Make(roots, request.StreamingGuideSlots,
                                                          request.StreamingDisplacementPoints,
                                                          request.StreamingSurfaceVertices, request.StreamingBones);
        FRepresentationDescriptor descriptor;
        descriptor.CpuBytes = FAssetByteSize::Actual(0);
        descriptor.DiskBytes = FAssetByteSize::Actual(0);
        descriptor.GpuBytes = std::max(layout.TotalBytes() + 65536u, entry.Descriptor.GpuBytes);
        // Capacity admission does not consume transfer twice. A separate
        // transient charge spends this frame's upload and is released at once;
        // the governor retains its per-frame upload tally after Release.
        auto& budget = RepresentationStreaming::Get();
        const bool wasResident = entry.Admitted;
        u64 layoutKey = layout.TotalBytes();
        for (const u64 value : { static_cast<u64>(roots), static_cast<u64>(request.StreamingGuideSlots),
                                 static_cast<u64>(request.StreamingDisplacementPoints),
                                 static_cast<u64>(request.StreamingSurfaceVertices),
                                 static_cast<u64>(request.StreamingBones), request.GpuRootSurfaceKey,
                                 static_cast<u64>(reinterpret_cast<uintptr_t>(request.Influence.Raw())) })
        {
            layoutKey = (layoutKey ^ value) * 1099511628211ull;
        }
        entry.LayoutKey = layoutKey;
        if (!budget.TryAdmit(key, descriptor, floor))
        {
            request.StreamingFallback = EGroomStreamingFallback::ResidentBudget;
            return false;
        }
        entry.Admitted = true;
        entry.Descriptor = descriptor;
        if (entry.UploadAdmittedFrame != m_StreamingFrame || entry.UploadAdmittedTick != m_CacheTick)
        {
            // Include CPU root updates even with a planned GPU root kernel:
            // unavailable compute can choose the CPU root fallback at integration.
            const u64 dynamic = static_cast<u64>(roots) * sizeof(GroomDeformRootRecord) +
                                static_cast<u64>(request.StreamingGuideSlots) * sizeof(GroomDeformSlotRecord) +
                                static_cast<u64>(request.StreamingDisplacementPoints) * sizeof(GroomDeformDisplacementRecord) +
                                static_cast<u64>(layout.BoneCount) * sizeof(glm::mat4) * 2u;
            descriptor.GpuBytes = 0;
            descriptor.UploadBytes = entry.Integrated && entry.IntegratedLayoutKey == layoutKey ? dynamic : layout.TotalBytes();
            const u64 uploadKey = key ^ 0x125755504c4f4144ull;
            if (!budget.TryAdmit(uploadKey, descriptor, floor))
            {
                request.StreamingFallback = EGroomStreamingFallback::UploadBudget;
                if (!wasResident)
                {
                    budget.Release(key);
                    entry.Admitted = false;
                }
                return false;
            }
            budget.Release(uploadKey);
            entry.UploadAdmittedFrame = m_StreamingFrame;
            entry.UploadAdmittedTick = m_CacheTick;
        }
        request.StreamingEntityKey = key;
        return true;
    }

    Ref<FPreparedGroomGeometry> GroomRenderPass::PreparedStreamingGeometry(const GroomStrandRequest& request) const
    {
        if (const auto found = m_StreamingDetails.find(request.StreamingKey); found != m_StreamingDetails.end())
        {
            const auto& prepared = found->second.Prepared;
            return prepared && prepared->Groom == request.Groom && prepared->Binding == request.Binding ? prepared : nullptr;
        }
        return nullptr;
    }

    void GroomRenderPass::CompleteStreamingUpload(u64 key, u64 uploadBytes, u64 uploadMicroseconds, u64 physicalBytes, u32 roots)
    {
        if (const auto found = m_StreamingDetails.find(key); found != m_StreamingDetails.end())
        {
            auto& entry = found->second;
            entry.Integrated = true;
            entry.RootCount = roots;
            RepresentationStreaming::Get().RecordUpload(uploadBytes, uploadMicroseconds);
            if (physicalBytes > entry.Descriptor.GpuBytes)
            {
                entry.Descriptor.GpuBytes = physicalBytes;
                (void)RepresentationStreaming::Get().ReconcileResidentGpuBytes(key, physicalBytes);
            }
            found->second.Prepared = nullptr;
            m_StreamingLoads.ReleaseStaging(found->second.StagingTicket);
            found->second.StagingTicket = 0;
        }
    }

    void GroomRenderPass::CompleteStreamingEntityUpload(u64 key, u64 physicalBytes, bool integrated)
    {
        if (const auto found = m_StreamingDetails.find(key); found != m_StreamingDetails.end())
        {
            auto& entry = found->second;
            // Creation already happened under a conservative admission envelope.
            // If backing exceeds it, charge the actual live bytes even under
            // pressure; later admission/retirement must never lose that ownership.
            if (physicalBytes > entry.Descriptor.GpuBytes)
            {
                entry.Descriptor.GpuBytes = physicalBytes;
                (void)RepresentationStreaming::Get().ReconcileResidentGpuBytes(key, physicalBytes);
            }
            entry.Integrated = integrated;
            entry.IntegratedLayoutKey = entry.LayoutKey;
        }
    }

    void GroomRenderPass::FinishStreamingFrame()
    {
        PruneRestPreparations();
        auto& budget = RepresentationStreaming::Get();
        if (m_StreamingEnabled)
        {
            // Enabling residency on an already-open eager scene must retire
            // its previous full streams too. The old soft cache cap otherwise
            // retains them indefinitely underneath the new optional budget.
            for (auto cached = m_Cache.begin(); cached != m_Cache.end();)
            {
                if (cached->second.StreamingKey == 0 && cached->second.LastUsedFrame != m_CacheTick)
                {
                    m_CacheBytes -= std::min(m_CacheBytes, cached->second.Bytes + cached->second.CoatBytes);
                    cached = m_Cache.erase(cached);
                    ++m_StreamingStats.Evictions;
                }
                else
                {
                    ++cached;
                }
            }
            PruneRestStreams();
        }
        for (auto it = m_StreamingDetails.begin(); it != m_StreamingDetails.end();)
        {
            const bool pressure = budget.IsUnderPressure();
            const bool used = m_StreamingEnabled && it->second.LastWanted == m_StreamingFrame;
            if (used && (it->second.Floor || !pressure))
            {
                ++it;
                continue;
            }
            const u64 key = it->first;
            if (m_StreamingLoads.IsPending(key))
            {
                (void)m_StreamingLoads.Cancel(key);
                ++m_StreamingStats.Cancelled;
            }
            it->second.Prepared = nullptr;
            m_StreamingLoads.ReleaseStaging(it->second.StagingTicket);
            it->second.StagingTicket = 0;
            // Frame lists borrow raw CPU run pointers. Eviction happens only
            // after both shadow and beauty consumers finished recording.
            for (auto cached = m_Cache.begin(); cached != m_Cache.end();)
            {
                if ((cached->second.StreamingKey != key && cached->second.StreamingEntityKey != key) ||
                    cached->second.LastUsedFrame == m_CacheTick)
                {
                    ++cached;
                    continue;
                }
                m_CacheBytes -= std::min(m_CacheBytes, cached->second.Bytes + cached->second.CoatBytes);
                cached = m_Cache.erase(cached);
                ++m_StreamingStats.Evictions;
            }
            // A still-used entry must remain charged until a later frame. Its
            // buffers will retire through the backend's completed-generation queue.
            const bool held = std::any_of(m_Cache.begin(), m_Cache.end(), [key](const auto& pair)
                                          { return pair.second.StreamingKey == key || pair.second.StreamingEntityKey == key; });
            if (held)
            {
                ++it;
                continue;
            }
            for (auto rest = m_RestStreams.begin(); rest != m_RestStreams.end();)
            {
                if (rest->second && rest->second->StreamingKey == key && rest->second->GetRefCount() <= 1u)
                {
                    m_CacheBytes -= std::min(m_CacheBytes, rest->second->Bytes);
                    rest = m_RestStreams.erase(rest);
                }
                else
                {
                    ++rest;
                }
            }
            budget.Release(key);
            it = m_StreamingDetails.erase(it);
        }
        m_StreamingStats.OptionalGpuBytes = 0;
        m_StreamingStats.FloorGpuBytes = 0;
        for (const auto& [key, entry] : m_StreamingDetails)
        {
            if (entry.Admitted)
            {
                (entry.Floor ? m_StreamingStats.FloorGpuBytes : m_StreamingStats.OptionalGpuBytes) += entry.Descriptor.GpuBytes;
            }
        }
    }

    // -- Rest streams prepared on a worker (#1839) ------------------------------
    //
    // A bound coat's rest stream is up to ~140 MiB of ribbon walked from every
    // selected strand. Built inline it cost the frame a coat crossed into a
    // finer tier 283-436 ms (the #1799 baseline, coats-closeup and
    // population-dolly). A coat already on screen does not need that frame:
    // it has a tier whose stream is built, so it keeps drawing it while a task
    // worker walks the new one -- the caster's order and pose and the stream's
    // reach included -- and the main thread then only creates the buffers.
    // Residency streaming did this for detail tiers already; this is the same
    // queue and payload, for the eager scenes every coat is in by default.
    //
    // A FIRST build has nothing to draw meanwhile. It stays the staged build
    // #1591 made it (one new rest stream a frame, the coat neither drawn nor
    // cast until built), which a scene-load wait waits out.

    bool GroomRenderPass::RestStreamResident(u64 key, const GroomBindingAsset* binding,
                                             const GroomStrandBuildSettings& build) const
    {
        const auto found = m_RestStreams.find(key);
        return found != m_RestStreams.end() && found->second && found->second->Binding.Raw() == binding &&
               found->second->Settings == build;
    }

    void GroomRenderPass::RememberDrawnTier(const GroomStrandRequest& request, u64 restKey)
    {
        DrawnTier& tier = m_DrawnTiers[ArrivalKey(request)];
        tier.Groom = request.Groom.Raw();
        tier.Binding = request.Binding.Raw();
        tier.LodLevel = request.LodLevel;
        tier.Representation = request.Lod.Representation;
        tier.VisibilityStep = request.Lod.VisibilityStep;
        tier.VisibilityFraction = request.Lod.VisibilityFraction;
        tier.ShadowStep = request.Lod.ShadowStep;
        tier.Build = request.Build;
        tier.Coat = request.Coat;
        tier.RestKey = restKey;
        tier.LastWanted = m_RestResolveTick;
    }

    void GroomRenderPass::RememberAcquiredTier(const GroomStrandRequest& request, u64 restKey)
    {
        if (m_RestPreparationOnWorker && m_GpuDeformation && request.Groom && request.Binding &&
            !request.IsCrossFadeSecondary())
        {
            RememberDrawnTier(request, restKey);
        }
    }

    bool GroomRenderPass::CoatPreparationNeverFits(const FRepresentationDescriptor& descriptor) const
    {
        const u64 needs = descriptor.CpuBytes.GetBytes().value_or(0u);
        const u64 queueBudget = m_StreamingLoads.GetStats().MaxStagingBytes;
        const u64 hostBudget = RepresentationStreaming::Get().GetStats().MaxStagingCpuBytes;
        return (queueBudget != 0u && needs > queueBudget) || (hostBudget != 0u && needs > hostBudget);
    }

    u32 GroomRenderPass::RestPreparationsInFlight() const
    {
        // Queued, running, prepared or uploading: each holds, or will hold, a
        // whole vertex array until the frame that builds it takes it.
        return static_cast<u32>(std::ranges::count_if(m_RestPreparations, [](const auto& entry)
                                                      { return !entry.second.Failed; }));
    }

    void GroomRenderPass::ResolveRestPreparation(GroomStrandRequest& request)
    {
        // Only a coat drawn through a shared rest stream. A fading coat's
        // outgoing copy draws the tier it is leaving, which is built.
        if (!m_RestPreparationOnWorker || !m_GpuDeformation || !request.Groom || !request.Binding ||
            request.IsCrossFadeSecondary())
        {
            return;
        }
        // A binding that does not span the base groom is refused by
        // AcquireRestStream and drawn on the CPU path; nothing to prepare.
        if (request.Binding->GetRootCount() != request.BuildSource().BaseCurveCount)
        {
            return;
        }
        const u64 key = RestStreamKey(request);
        if (m_RefusedRestStreams.contains(key))
        {
            return;
        }
        const u64 arrival = ArrivalKey(request);
        const auto remember = [&]
        { RememberDrawnTier(request, key); };
        auto preparation = m_RestPreparations.find(key);
        if (preparation != m_RestPreparations.end())
        {
            RestPreparation& entry = preparation->second;
            // Prepared from another groom or binding under the same handles (a
            // reload), or a hash collision: dropped, and prepared again.
            // Or built another way meanwhile (a herd mate's first build): no
            // coat will ever take it, and held it would count as in flight.
            if (entry.Groom != request.Groom || entry.Binding != request.Binding || entry.LodLevel != request.LodLevel ||
                !(entry.Settings == request.Build) || RestStreamResident(key, request.Binding.Raw(), request.Build))
            {
                const u64 load = RestPreparationLoadKey(key);
                if (m_StreamingLoads.IsPending(load))
                {
                    (void)m_StreamingLoads.Cancel(load);
                }
                entry.Prepared = nullptr;
                m_StreamingLoads.ReleaseStaging(std::exchange(entry.StagingTicket, 0u));
                m_StreamingLoads.ClearFailure(load);
                m_RestPreparations.erase(preparation);
                preparation = m_RestPreparations.end();
            }
            else
            {
                entry.LastWanted = m_RestResolveTick;
            }
        }

        // The tier the coat drew, while its stream is still built.
        const auto drawn = m_DrawnTiers.find(arrival);
        // Its LOD level is found again, not trusted: a level vector replaced
        // under the same groom must not hand the request a freed pointer.
        const auto levelOf = [&request](GroomRepresentation representation) -> const GroomLodLevel*
        {
            return representation == GroomRepresentation::Strand ? nullptr
                                                                 : request.Groom->FindLodLevel(representation);
        };
        const bool hasPrevious = drawn != m_DrawnTiers.end() && drawn->second.RestKey != key &&
                                 drawn->second.Groom == request.Groom.Raw() &&
                                 drawn->second.Binding == request.Binding.Raw() &&
                                 levelOf(drawn->second.Representation) == drawn->second.LodLevel &&
                                 RestStreamResident(drawn->second.RestKey, drawn->second.Binding, drawn->second.Build);

        // What to do is decided in one pure function (GroomPreparationDecision.h),
        // which GroomPreparationDecisionTest pins on the CPU.
        GroomRestPreparationState state;
        state.OnWorker = m_RestPreparationOnWorker;
        state.StreamResident = RestStreamResident(key, request.Binding.Raw(), request.Build);
        state.PreparationExists = preparation != m_RestPreparations.end();
        state.PreparationFailed = state.PreparationExists && preparation->second.Failed;
        state.PreparationUploaded = state.PreparationExists && preparation->second.UploadedVertices != nullptr;
        state.IntegrationGranted =
            m_RestIntegrationsGranted.contains(key) || m_RestIntegrationsGranted.size() < kRestIntegrationsPerFrame;
        state.HasPreviousTier = hasPrevious;
        state.InFlight = RestPreparationsInFlight();
        state.InFlightCap = kRestPreparationsInFlight;
        switch (DecideGroomRestPreparation(state))
        {
            case GroomRestPreparationAction::BuildHere:
                // Resident, a first build (staged, inline, #1591), or one the
                // worker failed (built inline, as before this existed).
                remember();
                return;
            case GroomRestPreparationAction::IntegrateNow:
                // Its vertices are on the GPU: AcquireRestStream builds the rest
                // of its buffers this frame, once for every coat that asks. Not
                // remembered as drawn here: if this frame's draw does not take it,
                // the tier the coat drew is still the one a later crossing keeps.
                // AcquireRestStream remembers it once it is built for the draw.
                m_RestIntegrationsGranted.insert(key);
                return;
            case GroomRestPreparationAction::StartAndKeepTier:
            {
                const u64 load = RestPreparationLoadKey(key);
                const Ref<GroomAsset> groom = request.Groom;
                const Ref<GroomBindingAsset> binding = request.Binding;
                const GroomLodLevel* level = request.LodLevel;
                const GroomStrandBuildSettings build = request.Build;
                const GroomCoatSettings coat = request.Coat;
                const Ref<GroomGuideInfluenceTable> influence = request.Influence;
                // A coat that bakes its self-shadow from the pose reads the
                // stream's centrelines the first frame it draws it (#1533).
                const bool withPoseSegments =
                    !request.CoatBakeAtRest && request.CoatShadow != GroomCoatShadowTechnique::None;
                // Captured by value and by reference count only: the worker reads
                // the immutable asset, binding and influence table, and nothing of
                // the entity, the scene or this pass. A coat destroyed meanwhile
                // stops asking, and the preparation is dropped (PruneRestPreparations).
                const FRepresentationDescriptor descriptor = DescribeGroomGeometry(request);
                const ERepresentationRequestResult queued =
                    m_StreamingLoads.Request(load, descriptor,
                                             [groom, binding, level, build, coat, influence, withPoseSegments,
                                              running = m_RestPreparationRunningHook]()
                                             {
                                                 if (running)
                                                 {
                                                     running();
                                                 }
                                                 return PrepareGroomGeometry(groom, binding, level, build, coat,
                                                                             influence, withPoseSegments)
                                                     .As<FRepresentationPayload>();
                                             });
                // A stream larger than the whole staging budget never fits,
                // however long it waits: built inline below, as a stopped queue's.
                const u64 needs = descriptor.CpuBytes.GetBytes().value_or(0u);
                const u64 queueBudget = m_StreamingLoads.GetStats().MaxStagingBytes;
                const u64 hostBudget = RepresentationStreaming::Get().GetStats().MaxStagingCpuBytes;
                const bool neverFits =
                    (queueBudget != 0u && needs > queueBudget) || (hostBudget != 0u && needs > hostBudget);
                if (queued == ERepresentationRequestResult::StagingBudget && !neverFits)
                {
                    // The staging a host set is full: the coat keeps the tier it
                    // drew and asks again next frame, as residency streaming's
                    // floor does. Building it here would be the frame this exists
                    // to remove.
                    if (!m_ReportedRestPreparationRefusal)
                    {
                        m_ReportedRestPreparationRefusal = true;
                        OLO_CORE_WARN("GroomRenderPass: a bound coat's REST strand geometry waits for worker staging "
                                      "(the staging budget is full); the coat keeps the tier it drew (further "
                                      "refusals not logged)");
                    }
                    break;
                }
                if (queued != ERepresentationRequestResult::Queued &&
                    queued != ERepresentationRequestResult::AlreadyPending)
                {
                    // The queue cannot take it (stopped, failed, or a stream
                    // larger than its whole staging budget): built inline as
                    // before, and said once -- kept on its last tier, the coat
                    // would never change tier again.
                    if (!m_ReportedRestPreparationRefusal)
                    {
                        m_ReportedRestPreparationRefusal = true;
                        OLO_CORE_WARN("GroomRenderPass: a bound coat's REST strand geometry could not be sent to a "
                                      "worker (request result {}); it is built on the main thread (further refusals "
                                      "not logged)",
                                      static_cast<u32>(std::to_underlying(queued)));
                    }
                    remember();
                    return;
                }
                RestPreparation& entry = m_RestPreparations[key];
                entry.Groom = groom;
                entry.Binding = binding;
                entry.LodLevel = level;
                entry.Settings = build;
                entry.LastWanted = m_RestResolveTick;
                ++m_RestPreparationStats.Started;
                OLO_CORE_TRACE("GroomRenderPass: preparing REST strand geometry for bound groom {} (at most {} strands) "
                               "on a worker; the coat draws the tier it drew until it is built",
                               static_cast<u64>(request.Handle), build.MaxStrands);
                break;
            }
            case GroomRestPreparationAction::KeepTier:
                break;
        }

        // Keep the tier the coat drew: its representation, its strand budget
        // and the build that stream was made with. The cross-fade (#1612)
        // starts when the new stream exists, from this tier.
        DrawnTier& previous = drawn->second;
        if (previous.LastWanted != m_RestResolveTick)
        {
            ++m_RestPreparationStats.CoatsOnPreviousTier; // once a frame, however many views resolve it
        }
        previous.LastWanted = m_RestResolveTick;
        request.LodLevel = previous.LodLevel;
        request.Lod.Representation = previous.Representation;
        request.Lod.VisibilityStep = previous.VisibilityStep;
        request.Lod.VisibilityFraction = previous.VisibilityFraction;
        request.Lod.ShadowStep = previous.ShadowStep;
        request.RestStreamHeld = true;
        // Named where nothing more fundamental already is: a hysteresis hold or
        // an uncooked level still explains the decision. A cross-fade refusal
        // does not survive -- this frame hands nothing over at all.
        if (!request.Lod.IsFallback())
        {
            request.Lod.Reason = GroomLodFallbackReason::RestStreamPreparing;
        }
        request.Build = previous.Build;
        request.Coat = previous.Coat;
    }

    GroomRenderPass::TakenRestPreparation GroomRenderPass::TakeRestPreparation(const GroomStrandRequest& request, u64 key)
    {
        const auto found = m_RestPreparations.find(key);
        // Only under this frame's grant (ResolveRestPreparation): a coat with no
        // tier to keep reaching a stream another coat prepared would otherwise
        // build a second prepared stream in a frame that allows one.
        if (found == m_RestPreparations.end() || !found->second.Prepared || !found->second.UploadedVertices ||
            !m_RestIntegrationsGranted.contains(key))
        {
            return {};
        }
        RestPreparation& entry = found->second;
        if (entry.Prepared->Groom != request.Groom || entry.Prepared->Binding != request.Binding ||
            !(entry.Settings == request.Build) || entry.LodLevel != request.LodLevel)
        {
            return {}; // ResolveRestPreparation drops it on the next resolve
        }
        TakenRestPreparation taken;
        taken.Prepared = std::move(entry.Prepared);
        taken.Vertices = std::move(entry.UploadedVertices);
        taken.StagingTicket = entry.StagingTicket;
        taken.UploadFrames = entry.UploadFrames;
        m_StreamingLoads.ClearFailure(RestPreparationLoadKey(key));
        m_RestPreparations.erase(found);
        return taken;
    }

    void GroomRenderPass::AdvanceRestUploads()
    {
        // THE PREPARED VERTICES, A BOUNDED SHARE A FRAME. One whole-buffer
        // creation of a 248 MiB stream cost a GL frame 928 ms in the acceptance
        // capture; the inline build's staged 16 MiB chunks did not. Only a
        // preparation some coat asked for this frame is advanced.
        u64& budget = m_RestUploadBudgetLeft;
        for (auto& [key, entry] : m_RestPreparations)
        {
            if (budget == 0u)
            {
                break;
            }
            if (!entry.Prepared || entry.UploadedVertices || entry.Failed || entry.LastWanted + 1u < m_RestResolveTick)
            {
                continue;
            }
            const FPreparedGroomGeometry& prepared = *entry.Prepared;
            const u64 totalBytes = static_cast<u64>(prepared.Vertices.Num()) * sizeof(GroomStrandVertex);
            constexpr u32 kChunkBytes = kGroomPrepareChunkVertices * static_cast<u32>(sizeof(GroomStrandVertex));
            const auto start = std::chrono::steady_clock::now();
            if (!entry.Upload)
            {
                if (totalBytes == 0u || totalBytes > std::numeric_limits<u32>::max())
                {
                    entry.Failed = true;
                    ++m_RestPreparationStats.Failed;
                    OLO_CORE_WARN("GroomRenderPass: a prepared REST strand stream of {} bytes cannot be one vertex "
                                  "buffer; the coat is built on the main thread instead, which refuses it too",
                                  totalBytes);
                    entry.Prepared = nullptr; // never read again: its staging goes now
                    m_StreamingLoads.ReleaseStaging(std::exchange(entry.StagingTicket, 0u));
                    continue;
                }
                // This eager destination is allocated before AcquireRestStream
                // takes ownership. Charge it to the same retirement budget.
                const RendererMemoryOwnerScope bufferOwner("GroomRenderPass", MemoryLifetime::Persistent);
                entry.Upload.emplace(static_cast<u32>(totalBytes), kChunkBytes);
            }
            ++entry.UploadFrames;
            const auto* bytes = reinterpret_cast<const u8*>(prepared.Vertices.GetData());
            u64 sent = 0;
            bool failed = false;
            while (budget > 0u && entry.Upload->GetWrittenBytes() < totalBytes)
            {
                const u64 written = entry.Upload->GetWrittenBytes();
                const u32 chunk = static_cast<u32>(std::min<u64>({ kChunkBytes, totalBytes - written, budget }));
                if (!entry.Upload->Append(bytes + written, chunk))
                {
                    failed = true;
                    break;
                }
                sent += chunk;
                budget -= std::min<u64>(budget, chunk);
            }
            if (!failed && entry.Upload->GetWrittenBytes() == totalBytes)
            {
                entry.UploadedVertices = entry.Upload->Finish();
                entry.Upload.reset();
                failed = !entry.UploadedVertices;
            }
            if (failed)
            {
                // Said by the upload; the coat is built the old way instead.
                // The payload is never read again (the next resolve builds
                // inline), so it and its staging go now: held, they would
                // refuse other requests until the record is pruned. The failed
                // record stays, so the next request still builds inline.
                entry.Upload.reset();
                entry.Failed = true;
                entry.Prepared = nullptr;
                m_StreamingLoads.ReleaseStaging(std::exchange(entry.StagingTicket, 0u));
                ++m_RestPreparationStats.Failed;
            }
            m_RestPreparationStats.UploadedBytes += sent;
            m_RestPreparationStats.UploadMicroseconds += static_cast<u64>(
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
        }
    }

    void GroomRenderPass::PruneRestPreparations()
    {
        for (auto it = m_RestPreparations.begin(); it != m_RestPreparations.end();)
        {
            if (it->second.LastWanted + 1u >= m_RestResolveTick)
            {
                ++it;
                continue;
            }
            // No coat asked for it this frame or the last -- it left the
            // screen, was destroyed, or changed tier again. (Not "this frame"
            // alone: a view that does not draw the coat may run first.) A queued one never runs; a
            // running one is abandoned, and its staging returns when the
            // worker does (FRepresentationLoadQueue::ReapAbandoned).
            const u64 load = RestPreparationLoadKey(it->first);
            if (m_StreamingLoads.IsPending(load))
            {
                (void)m_StreamingLoads.Cancel(load);
            }
            m_RestPreparationStats.Cancelled += it->second.Failed ? 0u : 1u;
            it->second.Prepared = nullptr;
            m_StreamingLoads.ReleaseStaging(it->second.StagingTicket);
            m_StreamingLoads.ClearFailure(load);
            it = m_RestPreparations.erase(it);
        }
        std::erase_if(m_DrawnTiers, [this](const auto& entry)
                      { return entry.second.LastWanted + kDrawnTierIdleTicks < m_RestResolveTick; });
        m_RestPreparationStats.InFlight = RestPreparationsInFlight();
        PruneCoatPreparations();
    }

    void GroomRenderPass::ReleaseRestPreparations()
    {
        for (auto& [key, entry] : m_RestPreparations)
        {
            const u64 load = RestPreparationLoadKey(key);
            if (m_StreamingLoads.IsPending(load))
            {
                (void)m_StreamingLoads.Cancel(load);
            }
            entry.Prepared = nullptr;
            m_StreamingLoads.ReleaseStaging(entry.StagingTicket);
            m_StreamingLoads.ClearFailure(load);
        }
        m_RestPreparations.clear();
        m_RestIntegrationsGranted.clear();
        m_RestPreparationStats.InFlight = 0;
        ReleaseCoatPreparations();
    }

    u64 GroomRenderPass::CoatPreparationKey(const SharedCoatVolumeKey& key) noexcept
    {
        // What the worker's bake reads -- not the body, which the frame it
        // lands marks -- so coats on different bodies share the walk and bin.
        u64 hash = 0xcbf29ce484222325ull;
        const auto mix = [&hash](u64 value)
        {
            hash ^= value + 0x9E3779B97F4A7C15ull + (hash << 6u) + (hash >> 2u);
        };
        mix(key.Handle);
        mix(reinterpret_cast<std::uintptr_t>(key.Groom));
        mix((static_cast<u64>(key.CurveCount) << 32u) | key.PointCount);
        mix((static_cast<u64>(key.MaxStrands) << 32u) | key.MaxSegments);
        mix((static_cast<u64>(key.MaxWidthCompensationBits) << 32u) | key.WidthScaleBits);
        mix(key.CoatDigest);
        mix(key.StreamingKey);
        mix(key.Binding);
        mix((static_cast<u64>(key.Representation) << 32u) | key.Resolution);
        mix((static_cast<u64>(key.PerVoxelBits) << 1u) | (key.GuidesOnly ? 1u : 0u));
        return hash;
    }

    u64 GroomRenderPass::PoseCoatPreparationKey(u64 cacheKey, u32 resolution, f32 widthScale, u32 poseStride) noexcept
    {
        u64 hash = 0x84222325cbf29ce4ull ^ cacheKey;
        const auto mix = [&hash](u64 value)
        {
            hash ^= value + 0x9E3779B97F4A7C15ull + (hash << 6u) + (hash >> 2u);
        };
        mix(resolution);
        mix(std::bit_cast<u32>(widthScale));
        mix(poseStride);
        mix(0x504f5345ull); // "POSE": never a rest bake's key
        return hash;
    }

    GroomRenderPass::CacheEntry* GroomRenderPass::FindCoatDonor(const GroomStrandRequest& request, u64 ticket,
                                                                u64 ownKey, bool fromPose)
    {
        const auto donor = m_CoatDonors.find(ticket);
        if (donor == m_CoatDonors.end() || donor->second.CacheKey == ownKey ||
            donor->second.Asset != request.Groom ||
            donor->second.CurveCount != request.Groom->GetCurveCount() ||
            donor->second.PointCount != request.Groom->GetPointCount())
        {
            return nullptr;
        }
        const auto found = m_Cache.find(donor->second.CacheKey);
        if (found == m_Cache.end())
        {
            return nullptr;
        }
        CacheEntry& lender = found->second;
        // A volume of the kind this bake makes: a posed coat draws a pose bake,
        // looked up where the strands are; a coat at rest draws a rest bake,
        // looked up at each strand's bind point.
        if (!lender.CoatVolume || lender.CoatBorrowed || lender.CoatBakedFromPose != fromPose)
        {
            return nullptr;
        }
        return &lender;
    }

    void GroomRenderPass::BorrowCoatVolume(CacheEntry& entry, CacheEntry& donor, u64 donorKey, u32& residentVolumes)
    {
        if (donor.CoatShared)
        {
            // A shared rest bake is never rewritten in place: held like a herd
            // mate holds it.
            AttachSharedCoatVolume(entry, donor.CoatShared, residentVolumes);
            entry.CoatLenderKey = 0;
        }
        else
        {
            // The lender's own volume. Its bytes stay the lender's; the texture
            // stays in the lender's ring, kept from an in-place rewrite while
            // this draws it (AcquireCoatVolume marks the slot bound).
            m_CacheBytes -= std::min(m_CacheBytes, entry.CoatBytes);
            entry.CoatBytes = 0;
            for (CacheEntry::CoatVolumeSlot& slot : entry.CoatRing)
            {
                slot = {};
            }
            entry.CoatSlot = 0;
            entry.CoatShared = nullptr;
            entry.CoatVolume = donor.CoatVolume;
            entry.CoatBody = donor.CoatBody;
            entry.CoatBoundsMin = donor.CoatBoundsMin;
            entry.CoatBoundsMax = donor.CoatBoundsMax;
            entry.CoatResolution = donor.CoatResolution;
            entry.CoatVoxelSize = donor.CoatVoxelSize;
            entry.CoatBodyVoxels = donor.CoatBodyVoxels;
            entry.CoatBakedWithSurface = donor.CoatBakedWithSurface;
            entry.CoatBakedFromPose = donor.CoatBakedFromPose;
            // No drift is measured against another tier's segments: the borrowed
            // volume is drawn as it is until this tier's lands.
            std::vector<glm::vec3>().swap(entry.CoatBakedPose);
            entry.CoatBakedFullSegments = 0;
            entry.CoatDriftVoxels = 0.0f;
            entry.CoatBuiltTick = donor.CoatBuiltTick;
            entry.CoatLenderKey = donorKey;
        }
        entry.CoatBorrowed = true;
        entry.CoatBorrowedSinceTick = m_RestResolveTick;
    }

    u32 GroomRenderPass::CoatPreparationsInFlight() const
    {
        return static_cast<u32>(std::ranges::count_if(m_CoatPreparations, [](const auto& entry)
                                                      { return !entry.second.Failed && !entry.second.Installed; }));
    }

    void GroomRenderPass::PruneCoatPreparations()
    {
        for (auto it = m_CoatPreparations.begin(); it != m_CoatPreparations.end();)
        {
            // Asked for this frame or the last, as a rest stream's (a view that
            // does not draw the coat may run first).
            if (it->second.LastWanted + 1u >= m_RestResolveTick)
            {
                ++it;
                continue;
            }
            const u64 load = CoatPreparationLoadKey(it->first);
            if (m_StreamingLoads.IsPending(load))
            {
                (void)m_StreamingLoads.Cancel(load);
            }
            m_RestPreparationStats.CoatVolumesCancelled += it->second.Failed || it->second.Installed ? 0u : 1u;
            it->second.Prepared = nullptr;
            m_StreamingLoads.ReleaseStaging(std::exchange(it->second.StagingTicket, 0u));
            m_StreamingLoads.ClearFailure(load);
            it = m_CoatPreparations.erase(it);
        }
        std::erase_if(m_CoatDonors, [this](const auto& donor)
                      { return donor.second.LastWanted + kCoatDonorIdleTicks < m_RestResolveTick; });
        m_RestPreparationStats.CoatVolumesInFlight = CoatPreparationsInFlight();
    }

    void GroomRenderPass::ReleaseCoatPreparations()
    {
        for (auto& [key, entry] : m_CoatPreparations)
        {
            const u64 load = CoatPreparationLoadKey(key);
            if (m_StreamingLoads.IsPending(load))
            {
                (void)m_StreamingLoads.Cancel(load);
            }
            entry.Prepared = nullptr;
            m_StreamingLoads.ReleaseStaging(std::exchange(entry.StagingTicket, 0u));
            m_StreamingLoads.ClearFailure(load);
        }
        m_CoatPreparations.clear();
        m_CoatDonors.clear();
        m_RestPreparationStats.CoatVolumesInFlight = 0;
    }
} // namespace OloEngine
