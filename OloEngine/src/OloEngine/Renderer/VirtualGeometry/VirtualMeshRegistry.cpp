#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Support/RendererSupport.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualMeshRegistry.h"

#include "OloEngine/Renderer/Commands/FrameDataBuffer.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/MemoryBarrierFlags.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/RendererAPI.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualLightmapUVPacking.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualSkinningBounds.h"
#include "OloEngine/Renderer/BoundingVolume.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualSkinningPacking.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualMeshBuilder.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualMeshProxy.h"

#include <glm/geometric.hpp>
#include <glm/matrix.hpp>

#include <algorithm>
#include <cmath>
#include <ranges>
#include <cstring>
#include <vector>

namespace OloEngine
{
    namespace
    {
        constexpr u32 kStateResident = 1u << 0;
        constexpr u32 kStateRequested = 1u << 1;
        constexpr u32 kStateTouched = 1u << 2;
        constexpr u64 kUploadRingBytes = 8ull * 1024 * 1024;

        // World AABB of a local AABB under an affine transform (issue #1149).
        //
        // The eight corners rather than centre + MaxScale * extent: the cheap
        // form over-estimates by up to sqrt(3) under rotation, and these bounds
        // decide which shadow pages a mover invalidates — an over-estimate there
        // costs redraws on every page around the object, every frame it moves.
        void TransformedBounds(const glm::mat4& transform, const glm::vec3& localMin, const glm::vec3& localMax,
                               glm::vec3& outMin, glm::vec3& outMax)
        {
            for (i32 corner = 0; corner < 8; ++corner)
            {
                const glm::vec3 local((corner & 1) != 0 ? localMax.x : localMin.x,
                                      (corner & 2) != 0 ? localMax.y : localMin.y,
                                      (corner & 4) != 0 ? localMax.z : localMin.z);
                const glm::vec3 world(transform * glm::vec4(local, 1.0f));
                if (corner == 0)
                {
                    outMin = world;
                    outMax = world;
                    continue;
                }
                outMin = glm::min(outMin, world);
                outMax = glm::max(outMax, world);
            }
        }
    } // namespace

    VirtualMeshRegistry& VirtualMeshRegistry::Get()
    {
        static VirtualMeshRegistry s_Instance;
        return s_Instance;
    }

    bool VirtualMeshRegistry::RegisterMeshSource(AssetHandle handle, const MeshSource& source)
    {
        if (auto it = m_EntryLookup.find(handle); it != m_EntryLookup.end())
        {
            return it->second.Valid;
        }

        // Fast path: a cooked blob (imported through the .omesh cache's VirtualMesh
        // section, or the asset pack's trailing blob) skips the whole
        // clusterize/simplify build. DeserializeSetFromBlob treats the blob as hostile
        // input and accepts only an "OVGS" set; a stale, foreign or corrupt one is
        // rebuilt at runtime (with the warning below) rather than failing the component.
        VirtualMeshSet built;
        bool haveBuilt = false;
        if (source.HasVirtualMeshBlob())
        {
            haveBuilt = VirtualMeshSerializer::DeserializeSetFromBlob(source.GetVirtualMeshBlob(), built);
            if (!haveBuilt)
            {
                OLO_CORE_WARN("VirtualMeshRegistry: cooked virtual-geometry blob failed validation for mesh asset {} — "
                              "rebuilding the cluster DAG from geometry",
                              static_cast<u64>(handle));
            }
        }
        if (!haveBuilt)
        {
            built = VirtualMeshBuilder::BuildSet(source);
        }

        // One MeshEntry per part, pushed contiguously so MeshParts is just a range. The pool
        // packing walks m_Entries and stays entirely part-agnostic.
        MeshParts parts;
        parts.FirstEntry = static_cast<u32>(m_Entries.Num());
        for (const VirtualMeshPart& part : built.Parts)
        {
            MeshEntry entry;
            entry.SubmeshIndex = part.SubmeshIndex;
            if (part.Dag.IsValid())
            {
                entry.Packed = PackVirtualMeshForGpu(part.Dag);
                entry.LevelCount = part.Dag.LevelCount;
                entry.SourceTriangleCount = part.Dag.SourceTriangleCount;
                entry.Valid = entry.Packed.IsValid();
                // Mesh-shader path eligibility (#813): one mesh workgroup
                // renders one cluster, so EVERY cluster must fit the declared
                // output limits. Decided per part at registration — the draw
                // loop routes per instance, never per cluster. (Invalid/empty
                // packed data is incompatible by IsMeshletCompatible's own
                // IsValid() guard — no external pre-check needed.)
                entry.MeshletCompatible = IsMeshletCompatible(entry.Packed);
                // Recorded now because the on-disk spill (#1151) releases both arrays this
                // test reads, and "spilled" must not read as "no uv2".
                entry.HasLightmapUVs = !entry.Packed.LightmapUVs.IsEmpty() &&
                                       entry.Packed.LightmapUVs.Num() == entry.Packed.Vertices.Num();
                // Same reason, for the same spill: IsSkinned() compares against Vertices,
                // which the spill releases. See MeshEntry::IsSkinned in the header.
                entry.IsSkinned = entry.Packed.IsSkinned();
                // Ray-tracing proxy (issue #1144). Built here because this is
                // the last place that holds the DAG — PackVirtualMeshForGpu
                // keeps only the pooled cluster records, and the coarsest cut
                // needs the group errors and the cluster triangle windows.
                entry.Proxy = BuildVirtualProxyMesh(part.Dag);
                // Mesh-local AABB (issue #1149) — the union of the cluster cull
                // spheres. Done here and not per frame: this is the only place
                // that already holds the packed cluster array, and the answer
                // never changes for a registered part.
                for (const VirtualClusterGpuRecord& cluster : entry.Packed.Clusters)
                {
                    const glm::vec3 centre(cluster.CullSphere);
                    const glm::vec3 radius(cluster.CullSphere.w);
                    if (!entry.HasBounds)
                    {
                        entry.LocalBoundsMin = centre - radius;
                        entry.LocalBoundsMax = centre + radius;
                        entry.HasBounds = true;
                        continue;
                    }
                    entry.LocalBoundsMin = glm::min(entry.LocalBoundsMin, centre - radius);
                    entry.LocalBoundsMax = glm::max(entry.LocalBoundsMax, centre + radius);
                }
            }
            parts.Valid = parts.Valid || entry.Valid;
            m_PoolsDirty = m_PoolsDirty || entry.Valid;
            m_Entries.Add(std::move(entry));
        }
        parts.Count = static_cast<u32>(m_Entries.Num()) - parts.FirstEntry;

        if (!parts.Valid)
        {
            OLO_CORE_WARN("VirtualMeshRegistry: Building the cluster DAG failed for mesh asset {} — "
                          "the VirtualMeshComponent will not render",
                          static_cast<u64>(handle));
        }
        else
        {
            OLO_CORE_TRACE("VirtualMeshRegistry: mesh asset {} registered as {} part(s)",
                           static_cast<u64>(handle), parts.Count);
        }

        m_EntryLookup.emplace(handle, parts);
        return parts.Valid;
    }

    bool VirtualMeshRegistry::IsRegistered(AssetHandle handle) const
    {
        return m_EntryLookup.contains(handle);
    }

    bool VirtualMeshRegistry::EnsureProxyGeometry(u32 entryIndex)
    {
        if (entryIndex >= static_cast<sizet>(m_Entries.Num()))
        {
            return false;
        }
        MeshEntry& entry = m_Entries[entryIndex];
        if (!entry.Valid || !entry.Proxy.IsValid())
        {
            return false;
        }
        if (entry.ProxyVertexBuffer && entry.ProxyIndexBuffer)
        {
            return true;
        }
        // No backend, no buffers. VertexBuffer::Create asserts on
        // RendererAPI::None, and the CPU-only tests and tools that drive this
        // registry headless are a legitimate caller — they simply have no
        // ray tracing to feed.
        if (RendererAPI::GetAPI() == RendererAPI::API::None)
        {
            return false;
        }

        // Bytes for the vertex buffer, ELEMENTS for the index buffer — the two
        // Create() overloads disagree on the unit and always have (see
        // MeshSource::BuildVertexBuffer / BuildIndexBuffer).
        const auto vertexBytes = static_cast<u32>(static_cast<sizet>(entry.Proxy.Vertices.Num()) * sizeof(Vertex));
        entry.ProxyVertexBuffer = VertexBuffer::Create(static_cast<const void*>(entry.Proxy.Vertices.GetData()),
                                                       vertexBytes);
        if (entry.ProxyVertexBuffer)
        {
            // The same layout MeshSource::BuildVertexBuffer sets. The BLAS
            // build reads the device address and a stride, not the layout, but
            // a vertex buffer whose layout disagrees with its contents is a
            // trap for the next consumer.
            entry.ProxyVertexBuffer->SetLayout(Vertex::GetLayout());
        }
        entry.ProxyIndexBuffer = IndexBuffer::Create(entry.Proxy.Indices.GetData(),
                                                     static_cast<u32>(entry.Proxy.Indices.Num()));
        if (!entry.ProxyVertexBuffer || !entry.ProxyIndexBuffer)
        {
            // Partial success is worse than none: a vertex buffer with no
            // index buffer would be a live GPU allocation nothing can trace.
            entry.ProxyVertexBuffer = nullptr;
            entry.ProxyIndexBuffer = nullptr;
            return false;
        }

        OLO_CORE_TRACE("VirtualMeshRegistry: ray-tracing proxy for part {} is {} triangles / {} vertices "
                       "(from {} source triangles)",
                       entryIndex, entry.Proxy.TriangleCount(), static_cast<sizet>(entry.Proxy.Vertices.Num()),
                       entry.Proxy.SourceTriangleCount);
        return true;
    }

    void VirtualMeshRegistry::Invalidate(AssetHandle handle)
    {
        auto it = m_EntryLookup.find(handle);
        if (it == m_EntryLookup.end())
        {
            return;
        }

        // Drop the lookup and mark the mesh's parts dead. The MeshEntry slots themselves are
        // left in place (never erased): entry indices are baked into MeshParts::FirstEntry for
        // every OTHER registered mesh, and the pool packing walks m_Entries positionally — so
        // erasing would silently rebase every mesh after this one. RebuildPools skips !Valid
        // entries, so a dead run costs a few hundred bytes of CPU-side geometry until the next
        // Shutdown; the GPU arenas are reclaimed on the next rebuild.
        //
        // Without this, RegisterMeshSource's cache-by-AssetHandle was permanent: hot-reloading
        // a MeshSource left the OLD cluster DAG live for the rest of the process (the caller
        // takes the IsRegistered() fast path and never rebuilds), so the virtual path kept
        // drawing the pre-edit geometry — self-consistently, since the DAG bakes its own copy
        // of the vertices, and therefore with nothing to trip a validation check.
        for (u32 i = 0; i < it->second.Count; ++i)
        {
            MeshEntry& entry = m_Entries[it->second.FirstEntry + i];
            entry.Valid = false;
            entry.Packed = {};
            // The proxy is cooked geometry like the rest of the DAG, so a
            // source reload invalidates it too. Leaving it would trace the
            // pre-edit silhouette while the raster path drew the new one —
            // the same self-consistent staleness this function exists for.
            entry.Proxy = {};
            entry.ProxyVertexBuffer = nullptr;
            entry.ProxyIndexBuffer = nullptr;
            // The spilled pages in the store belong to the OLD cook. Unbind them; the file's
            // bytes are simply never read again (the store is append-only and session-scoped,
            // so there is nothing to reclaim before Shutdown deletes the whole file).
            entry.StorePageBase = VirtualGeometryPageStore::kInvalidMesh;
            entry.HasLightmapUVs = false;
            entry.IsSkinned = false;
        }
        m_EntryLookup.erase(it);
        m_BlendRejectionWarned.erase(static_cast<u64>(handle));
        m_PoolsDirty = true;

        OLO_CORE_TRACE("VirtualMeshRegistry: invalidated cluster DAG for mesh asset {} (source reloaded)",
                       static_cast<u64>(handle));
    }

    bool VirtualMeshRegistry::MeshHasLightmapUVs(AssetHandle handle) const
    {
        // Every PART of the mesh must carry the stream, not merely one: a draw
        // samples per part, and a part whose cook predates the unwrap would read
        // the tail region a sibling part wrote. All-or-nothing, like the blob's
        // own LightmapUVCount validation (issue #867).
        const MeshParts parts = FindParts(handle);
        if (!parts.Valid || parts.Count == 0)
        {
            return false;
        }
        for (u32 i = 0; i < parts.Count; ++i)
        {
            // HasLightmapUVs rather than the two arrays it was derived from: the on-disk
            // backing store (#1151) releases them, and a spilled mesh must not read as a mesh
            // whose cook predates its unwrap.
            if (!GetEntry(parts.FirstEntry + i).HasLightmapUVs)
            {
                return false;
            }
        }
        return true;
    }

    bool VirtualMeshRegistry::MeshIsSkinned(AssetHandle handle) const
    {
        // ANY part, deliberately NOT the all-or-nothing rule MeshHasLightmapUVs
        // uses, and the difference is not an inconsistency.
        //
        // A uv2 region is published PER MESH, so a mesh whose parts disagree
        // would address a sibling's charts — there is no per-part gate to save
        // it. Skinning has one: PrepareFrame decides per part, on that part's own
        // recorded MeshEntry::IsSkinned. So "some parts of this mesh deform" is a
        // state
        // the runtime can represent exactly, and it is the CORRECT state for the
        // ordinary case that produces it — a static prop submesh parented into a
        // rigged character's file, which carries no bone weights and genuinely
        // does not deform.
        //
        // Requiring every part would make that whole character render in its
        // rest pose because one prop was not weighted.
        const MeshParts parts = FindParts(handle);
        if (!parts.Valid || parts.Count == 0)
        {
            return false;
        }
        for (u32 i = 0; i < parts.Count; ++i)
        {
            if (GetEntry(parts.FirstEntry + i).IsSkinned)
            {
                return true;
            }
        }
        return false;
    }

    VirtualMeshRegistry::MeshParts VirtualMeshRegistry::FindParts(AssetHandle handle) const
    {
        if (auto it = m_EntryLookup.find(handle); it != m_EntryLookup.end())
        {
            return it->second;
        }
        return {};
    }

    void VirtualMeshRegistry::BeginFrame()
    {
        m_Submissions.Reset();
        m_FrameInstances.Reset();
        m_TotalFrameClusterCount = 0;
        m_FramePrepared = false;
        m_FramePreparedResult = false;
        m_ResidencyProcessed = false;
        m_SubmissionDiagnostics = {};
    }

    void VirtualMeshRegistry::Submit(const VirtualMeshSubmission& submission)
    {
        m_Submissions.Add(submission);
    }

    void VirtualMeshRegistry::SetPageBudgetSlots(u32 budgetSlots)
    {
        if (m_BudgetSlotsSetting != budgetSlots)
        {
            m_BudgetSlotsSetting = budgetSlots;
            m_PoolsDirty = true; // arenas + residency rebuild on next frame
        }
    }

    void VirtualMeshRegistry::SetPageBacking(VirtualPageBacking backing)
    {
        if (m_PageBacking == backing)
        {
            return;
        }
        m_PageBacking = backing;
        if (backing == VirtualPageBacking::Memory && m_PageStore.IsOpen())
        {
            // Not a silent no-op: the meshes already spilled have no in-memory copy left, so
            // they keep reading from the store. Only meshes registered from here on keep their
            // payload in RAM.
            OLO_CORE_WARN("VirtualMeshRegistry: page backing set back to Memory, but {} page(s) are already "
                          "spilled to '{}' — those keep faulting in from disk (their RAM copy is gone). "
                          "Only meshes registered from now on stay in memory.",
                          m_PageStore.GetStats().PagesWritten, m_PageStore.GetPath().string());
        }
        m_PoolsDirty = true; // the spill happens in RebuildPools
    }

    void VirtualMeshRegistry::SpillPagesToStore()
    {
        OLO_PROFILE_FUNCTION();

        if (m_PageBacking != VirtualPageBacking::Disk)
        {
            return;
        }
        for (MeshEntry& entry : m_Entries)
        {
            if (!entry.Valid || entry.StorePageBase != VirtualGeometryPageStore::kInvalidMesh ||
                entry.Packed.Pages.IsEmpty())
            {
                continue;
            }
            u32 const base = m_PageStore.AddMesh(entry.Packed);
            if (base == VirtualGeometryPageStore::kInvalidMesh)
            {
                // AddMesh already said why. Keeping the payload in RAM is the only correct
                // response — there is no other source for those bytes — so this mesh simply
                // does not participate in on-disk streaming.
                continue;
            }
            entry.StorePageBase = base;
            // Release the geometry, not the metadata: Clusters/Groups/Pages are read on every
            // pool rebuild and are what the resident buffers are sized from.
            entry.Packed.Vertices = {};
            entry.Packed.LightmapUVs = {};
            entry.Packed.Indices = {};
        }
    }

    void VirtualMeshRegistry::PublishPageStoreStats()
    {
        // Collect finished reads first. Every other path into the completion queue runs only
        // while pages are being requested, so a settled camera (or a fully-resident early
        // return in ProcessResidency) would otherwise freeze PageFaultsInFlight at its last
        // value and leave those payloads staged.
        m_PageStore.Poll();
        const VirtualPageStoreStats& store = m_PageStore.GetStats();
        m_ResidencyStats.StreamingFromDisk = m_PageStore.IsOpen();
        m_ResidencyStats.PageFaultsInFlight = store.ReadsInFlight;
        m_ResidencyStats.PagesStaged = store.PagesReady;
        m_ResidencyStats.PageFaultsIssued = store.ReadsIssued;
        m_ResidencyStats.PageReadFailures = store.ReadsFailed;
        m_ResidencyStats.PageBytesRead = store.BytesRead;
        m_ResidencyStats.PageBytesSpilled = store.BytesWritten;
        m_ResidencyStats.PageStagingBytes = store.StagingBytes;
        m_ResidencyStats.PageStagingPeakBytes = store.PeakStagingBytes;
        m_ResidencyStats.PageStagedDiscards = store.StagedDiscards;
        m_ResidencyStats.FailedPages = m_FailedPages;
    }

    void VirtualMeshRegistry::CopyThroughRing(RHI::ResourceHandle targetBuffer, u64 targetOffset,
                                              const void* payload, u64 bytes)
    {
        if (bytes == 0)
        {
            return;
        }

        // Reserve waits out only the fences still covering the reused range
        // (GPUCircularBuffer, #704) — the old hand-rolled ring stalled the
        // whole device on wrap. nullptr means the payload exceeds the ring (or
        // the ring never mapped): direct upload.
        u64 ringOffset = 0;
        u8* dst = m_UploadRing.IsCreated() ? m_UploadRing.Reserve(bytes, ringOffset) : nullptr;
        if (dst == nullptr)
        {
            RenderCommand::UploadBufferSubData(targetBuffer, targetOffset, bytes, payload);
            return;
        }

        std::memcpy(dst, payload, bytes);
        RenderCommand::CopyBufferSubData(m_UploadRing.GetDeviceHandle(), targetBuffer, ringOffset, targetOffset,
                                         bytes);
        m_UploadRing.Commit(bytes);
    }

    VirtualMeshRegistry::PageLoadResult VirtualMeshRegistry::LoadPage(u32 pageIndex, bool allowAsync)
    {
        PageRuntime& page = m_Pages[pageIndex];
        if (page.Resident)
        {
            return PageLoadResult::Loaded;
        }
        if (page.LoadFailed)
        {
            return PageLoadResult::NotLoaded;
        }

        const MeshEntry& entry = m_Entries[page.MeshEntryIndex];
        const VirtualMeshGpuData& packed = entry.Packed;

        // ---- 1. Get the bytes BEFORE touching the slot cache (issue #1151) --------------
        //
        // Order matters and is the whole reason the fault-in is a separate step: allocating a
        // slot first would evict a live page (LRU) to make room for geometry that has not
        // arrived, so a camera sweep under a tight budget would trade resident pages for empty
        // slots and the cut would get COARSER the harder it streamed.
        //
        // These point either into the mesh's still-resident packed arrays or into the store's
        // staged payload. The store's payload is PAGE-LOCAL (index 0 = the page's first
        // vertex), so the source offset differs between the two — everything after this reads
        // the three pointers and never the offsets again.
        const VirtualGpuVertex* vertexSource = nullptr;
        const glm::vec2* lightmapSource = nullptr;
        const u32* indexSource = nullptr;
        VirtualPagePayload blockingPayload;
        bool consumedFromStore = false;
        u32 const storePage = page.EntryPageIndex;

        if (entry.StorePageBase != VirtualGeometryPageStore::kInvalidMesh)
        {
            const VirtualPagePayload* payload = nullptr;
            bool ok = false;
            if (allowAsync)
            {
                switch (m_PageStore.Fetch(entry.StorePageBase, storePage, payload))
                {
                    case VirtualGeometryPageStore::FetchState::Ready:
                        ok = true;
                        consumedFromStore = true;
                        break;
                    case VirtualGeometryPageStore::FetchState::Pending:
                        // The honest answer: not yet. The page stays non-resident, its group's
                        // request bit stays set, and the cut holds at a resident ancestor
                        // until a later frame finds it Ready. Counted in
                        // VirtualResidencyStats::PageFaultsInFlight, never silent.
                        return PageLoadResult::Pending;
                    case VirtualGeometryPageStore::FetchState::Deferred:
                        // The store had no room to start a read. Nothing was begun for this
                        // page, so it must NOT spend the caller's per-frame budget — otherwise
                        // a frame whose in-flight cap is already full burns its whole budget
                        // on refusals and never reaches the pages that are already Ready.
                        return PageLoadResult::NotLoaded;
                    case VirtualGeometryPageStore::FetchState::Failed:
                        break;
                }
            }
            else if (m_PageStore.ReadPageBlocking(entry.StorePageBase, storePage, blockingPayload))
            {
                payload = &blockingPayload;
                ok = true;
            }

            if (!ok)
            {
                // The store already logged which page and why. Mark it so the request path
                // stops asking, and count it — a page that can never load leaves its clusters
                // permanently at a coarser ancestor, which is a visible quality loss and must
                // not be invisible in the stats.
                page.LoadFailed = true;
                ++m_FailedPages;
                return PageLoadResult::NotLoaded;
            }
            vertexSource = payload->Vertices.GetData();
            lightmapSource = payload->LightmapUVs.IsEmpty() ? nullptr : payload->LightmapUVs.GetData();
            indexSource = payload->Indices.GetData();
        }
        else
        {
            // Empty-guarded: `data()` may be null on an empty vector and null + n is undefined
            // even where nothing is read through it. A page with no vertices or no indices is
            // degenerate rather than impossible, and CopyThroughRing already no-ops on 0 bytes.
            vertexSource = packed.Vertices.IsEmpty() ? nullptr : packed.Vertices.GetData() + page.Info.VertexOffset;
            lightmapSource = entry.HasLightmapUVs ? packed.LightmapUVs.GetData() + page.Info.VertexOffset : nullptr;
            indexSource = packed.Indices.IsEmpty() ? nullptr : packed.Indices.GetData() + page.Info.IndexOffset;
        }

        // ---- 2. Allocate a slot through the shared paged-cache substrate (#704) ---------
        // Free slot first, else the policy delegates back to SelectResidencyVictim (the exact
        // pre-#704 LRU scan) and the victim's slot transfers to this page —
        // OnResidencyEvicted does the victim's bookkeeping via the eviction listener. Failure
        // means the budget is exhausted by pinned/in-use pages; the coarser cut keeps
        // rendering.
        SlotCache::ObjectAllocation slotAlloc;
        if (!m_SlotCache.AllocatePages(static_cast<u64>(pageIndex), 1, slotAlloc))
        {
            if (consumedFromStore)
            {
                // End the lease but KEEP the bytes: they are already read, the staged cap
                // bounds how many such payloads can accumulate, and the next frame's retry
                // finds them Ready instead of re-reading the identical page off disk.
                // Dropping them here turned a full slot arena into read amplification —
                // BytesRead climbing with PageUploads flat. Ending the lease matters as much
                // as keeping the bytes: a payload nobody released can never be trimmed.
                m_PageStore.Release(entry.StorePageBase, storePage, /*keepStaged=*/true);
            }
            return PageLoadResult::NotLoaded;
        }
        u32 const slot = slotAlloc.m_StartPage;

        // Geometry payloads into the arena slot
        u64 const slotVertexBase = static_cast<u64>(slot) * m_SlotVertexCapacity;
        u64 const slotIndexBase = static_cast<u64>(slot) * m_SlotIndexCapacity;
        CopyThroughRing(m_VertexBuffer->GetRHIHandle(), slotVertexBase * sizeof(VirtualGpuVertex),
                        vertexSource, static_cast<u64>(page.Info.VertexCount) * sizeof(VirtualGpuVertex));
        CopyThroughRing(m_IndexBuffer, slotIndexBase * sizeof(u32),
                        indexSource, static_cast<u64>(page.Info.IndexCount) * sizeof(u32));

        // The page's baked lightmap uv2, packed four pairs to a 32-byte element
        // (issue #867). A page's vertices always start at slot-local index 0,
        // and m_SlotVertexCapacity is 4-aligned, so the destination element is
        // exactly `uvBase + slotVertexBase / 4` and the lane of slot-local
        // vertex i is `i & 3` — no per-page offset math, which is the whole
        // reason the capacity is rounded.
        if (m_LightmapUVBaseElement != 0 && lightmapSource != nullptr)
        {
            // Packed slot-locally from 0, which is legal only because a page's
            // vertices start at slot-local 0 AND m_SlotVertexCapacity is
            // 4-aligned — see VirtualLightmapUVPacking.h. The lane of a
            // slot-local index therefore equals the lane of its global index,
            // which is what the shader relies on.
            u32 const packedElements = VirtualLightmapUVElementCount(page.Info.VertexCount);
            TArray<VirtualGpuVertex> uvStaging(packedElements);
            for (u32 v = 0; v < page.Info.VertexCount; ++v)
            {
                PackVirtualLightmapUV(uvStaging[VirtualLightmapUVElementOffset(v)], v, lightmapSource[v]);
            }
            CopyThroughRing(m_VertexBuffer->GetRHIHandle(),
                            (static_cast<u64>(m_LightmapUVBaseElement) +
                             VirtualLightmapUVElementOffset(static_cast<u32>(slotVertexBase))) *
                                sizeof(VirtualGpuVertex),
                            uvStaging.GetData(),
                            static_cast<u64>(packedElements) * sizeof(VirtualGpuVertex));
        }

        // The page's skin bindings, packed two to a 32-byte element (issue
        // #1150). Same slot-local-from-0 packing the uv2 tail above uses, and
        // legal for the same two reasons: a page's vertices start at slot-local
        // index 0, and m_SlotVertexCapacity is 4-aligned and therefore also
        // 2-aligned, so a global index's lane equals its slot-local lane.
        if (m_SkinningBaseElement != 0 && entry.IsSkinned)
        {
            u32 const packedElements = VirtualSkinningElementCount(page.Info.VertexCount);
            TArray<VirtualGpuVertex> skinStaging(packedElements);
            for (u32 v = 0; v < page.Info.VertexCount; ++v)
            {
                PackVirtualSkinning(skinStaging[VirtualSkinningElementOffset(v)], v,
                                    packed.Skinning[page.Info.VertexOffset + v]);
            }
            CopyThroughRing(m_VertexBuffer->GetRHIHandle(),
                            (static_cast<u64>(m_SkinningBaseElement) +
                             VirtualSkinningElementOffset(static_cast<u32>(slotVertexBase))) *
                                sizeof(VirtualGpuVertex),
                            skinStaging.GetData(),
                            static_cast<u64>(packedElements) * sizeof(VirtualGpuVertex));
        }

        // Rebase the page's cluster records onto the live slot and publish them
        // (contiguous range in the pooled cluster buffer).
        TArray<VirtualClusterGpuRecord> rebased(page.Info.ClusterCount);
        for (u32 c = 0; c < page.Info.ClusterCount; ++c)
        {
            VirtualClusterGpuRecord record = m_PooledClusters[page.PooledFirstCluster + c];
            record.VertexBase = static_cast<u32>(slotVertexBase) + (record.VertexBase - page.Info.VertexOffset);
            record.IndexBase = static_cast<u32>(slotIndexBase) + (record.IndexBase - page.Info.IndexOffset);
            rebased[c] = record;
        }
        m_ClusterBuffer->SetData(rebased.GetData(),
                                 static_cast<u32>(static_cast<sizet>(rebased.Num()) * sizeof(VirtualClusterGpuRecord)),
                                 page.PooledFirstCluster * static_cast<u32>(sizeof(VirtualClusterGpuRecord)));

        if (consumedFromStore)
        {
            m_PageStore.Release(entry.StorePageBase, storePage);
        }

        page.SlotIndex = slot;
        page.Resident = true;
        page.LastUsedFrame = m_FrameCounter;
        m_GroupStatesCpu[page.PooledGroup] |= kStateResident;
        m_DirtyResidencyGroups.Add(page.PooledGroup);
        ++m_ResidencyStats.PageUploads;
        ++m_ResidencyStats.ResidentPages;
        return PageLoadResult::Loaded;
    }

    void VirtualMeshRegistry::OnResidencyEvicted(u32 pageIndex)
    {
        // The slot itself has already been reclaimed by the cache (transferred
        // to the requesting page); this is only the registry-side bookkeeping.
        PageRuntime& page = m_Pages[pageIndex];
        if (!page.Resident)
        {
            return;
        }
        page.SlotIndex = kNoSlot;
        page.Resident = false;
        m_GroupStatesCpu[page.PooledGroup] &= ~kStateResident;
        m_DirtyResidencyGroups.Add(page.PooledGroup);
        ++m_ResidencyStats.PageEvictions;
        --m_ResidencyStats.ResidentPages;
    }

    bool VirtualMeshRegistry::SelectResidencyVictim(u64 excludePage, u64& outPage) const
    {
        u32 victim = kNoSlot;
        u64 oldestUse = ~0ull;
        auto const pageCount = static_cast<u32>(m_Pages.Num());
        for (u32 p = 0; p < pageCount; ++p)
        {
            const PageRuntime& candidate = m_Pages[p];
            if (p == excludePage || !candidate.Resident || candidate.Pinned ||
                candidate.LastUsedFrame >= m_FrameCounter)
            {
                continue;
            }
            if (candidate.LastUsedFrame < oldestUse)
            {
                oldestUse = candidate.LastUsedFrame;
                victim = p;
            }
        }
        if (victim == kNoSlot)
        {
            return false;
        }
        outPage = victim;
        return true;
    }

    void VirtualMeshRegistry::RebuildPools()
    {
        OLO_PROFILE_FUNCTION();

        TArray<VirtualGroupGpuRecord> groups;
        m_PooledClusters.Reset();
        m_Pages.Reset();
        m_PageOfPooledGroup.Reset();
        m_SlotCache.Destroy();
        m_ResidencyStats = {};

        // Spill first (issue #1151): the pinned and eager loads below read through the store
        // for any mesh that has one, and doing it here means a mesh registered after the last
        // rebuild joins the store on this pass rather than the next.
        //
        // The store's two caps are derived from the per-frame page budget rather than set
        // independently, because they are the same quantity seen from three sides: a frame
        // attends to at most m_MaxPageUploadsPerFrame pages, so at most that many reads can be
        // outstanding, and a staged payload only has to survive until the next frame reaches
        // it — doubled to leave headroom for a poll that applies two snapshots at once.
        m_PageStore.SetMaxReadsInFlight(m_MaxPageUploadsPerFrame);
        m_PageStore.SetMaxStagedPages(m_MaxPageUploadsPerFrame * 2u);
        SpillPagesToStore();
        m_FailedPages = 0;

        u32 maxPageVertices = 0;
        u32 maxPageIndices = 0;
        u32 pinnedPages = 0;

        for (u32 entryIndex = 0; entryIndex < static_cast<sizet>(m_Entries.Num()); ++entryIndex)
        {
            MeshEntry& entry = m_Entries[entryIndex];
            if (!entry.Valid)
            {
                continue;
            }

            entry.ClusterBase = static_cast<u32>(m_PooledClusters.Num());
            entry.GroupBase = static_cast<u32>(groups.Num());

            for (const VirtualClusterGpuRecord& record : entry.Packed.Clusters)
            {
                VirtualClusterGpuRecord pooled = record; // geometry bases stay MESH-LOCAL until the page loads
                pooled.GroupIndex += entry.GroupBase;
                if (pooled.RefinedGroup != VirtualClusterGpuRecord::kNoRefinedGroup)
                {
                    pooled.RefinedGroup += entry.GroupBase;
                }
                m_PooledClusters.Add(pooled);
            }
            groups.Append(entry.Packed.Groups);

            auto const entryPageCount = static_cast<u32>(entry.Packed.Pages.Num());
            for (u32 entryPage = 0; entryPage < entryPageCount; ++entryPage)
            {
                const VirtualPageInfo& info = entry.Packed.Pages[entryPage];
                PageRuntime page;
                page.Info = info;
                page.MeshEntryIndex = entryIndex;
                page.EntryPageIndex = entryPage;
                page.PooledGroup = entry.GroupBase + info.GroupIndex;
                page.PooledFirstCluster = entry.ClusterBase + info.FirstCluster;
                page.Pinned = info.Pinned;
                maxPageVertices = std::max(maxPageVertices, info.VertexCount);
                maxPageIndices = std::max(maxPageIndices, info.IndexCount);
                pinnedPages += info.Pinned ? 1u : 0u;
                m_Pages.Add(page);
            }
        }

        if (m_PooledClusters.IsEmpty())
        {
            return;
        }
        m_PageOfPooledGroup = TArray<u32>(groups.Num(), kNoSlot);
        for (u32 p = 0; p < static_cast<sizet>(m_Pages.Num()); ++p)
        {
            m_PageOfPooledGroup[m_Pages[p].PooledGroup] = p;
        }

        // Slot arenas: uniform slot capacity = largest page; slot count from the
        // budget (0 = eager: every page resident, no streaming pressure). A
        // budget below pinned + headroom cannot make progress — clamp with a warn.
        // Rounded UP to a multiple of 4 (issue #867). The uv2 tail packs four
        // pairs per 32-byte element, so a slot's uv2 sub-region is exactly
        // cap/4 elements and `slot * cap` is always 4-aligned — which is what
        // lets the shader turn a global vertex index into (element, lane) with
        // no per-page fixup. Rounding costs at most 3 unused vertices a slot.
        m_SlotVertexCapacity = (std::max(maxPageVertices, 1u) + 3u) & ~3u;
        m_SlotIndexCapacity = std::max(maxPageIndices, 1u);
        auto const totalPages = static_cast<u32>(m_Pages.Num());
        u32 slotCount = (m_BudgetSlotsSetting == 0) ? totalPages
                                                    : std::min(m_BudgetSlotsSetting, totalPages);
        u32 const minimumSlots = std::min(pinnedPages + 2u, totalPages);
        if (slotCount < minimumSlots)
        {
            OLO_CORE_WARN("VirtualMeshRegistry: page budget {} below pinned+headroom minimum {} — clamping",
                          slotCount, minimumSlots);
            slotCount = minimumSlots;
        }
        m_SlotCount = slotCount;
        m_ResidencyStats.TotalPages = totalPages;
        m_ResidencyStats.PinnedPages = pinnedPages;
        m_ResidencyStats.BudgetSlots = slotCount;

        // The slot arena's residency directory (#704). Directory-only (no atom
        // storage — the payload arenas are below) and HostOnly (no shader reads
        // it). The substrate hands out free slots lowest-index-first, matching
        // the ascending order the old hand-rolled free list produced. A zero
        // page count (a registered mesh set with no streamable pages) leaves
        // the cache uncreated — LoadPage is unreachable then.
        if (slotCount > 0)
        {
            bool const cacheCreated = m_SlotCache.Create(0, slotCount, GPUCacheBacking::HostOnly);
            OLO_CORE_ASSERT(cacheCreated, "VirtualMeshRegistry: slot cache creation cannot fail host-side");
            m_SlotCache.GetPolicy().SetVictimSelector([this](u64 excludePage, u64& outPage)
                                                      { return SelectResidencyVictim(excludePage, outPage); });
            m_SlotCache.SetEvictionListener([this](const u64& victimPage)
                                            { OnResidencyEvicted(static_cast<u32>(victimPage)); });
        }

        auto uploadPool = [](Ref<StorageBuffer>& buffer, u32 binding, const void* dataPtr, sizet bytes)
        {
            auto const size = static_cast<u32>(bytes);
            if (!buffer || buffer->GetSize() < size)
            {
                buffer = StorageBuffer::Create(size, binding, StorageBufferUsage::DynamicDraw);
            }
            if (dataPtr != nullptr && size > 0)
            {
                buffer->SetData(dataPtr, size, 0);
            }
        };

        uploadPool(m_ClusterBuffer, ShaderBindingLayout::SSBO_VIRTUAL_CLUSTERS,
                   m_PooledClusters.GetData(), static_cast<sizet>(m_PooledClusters.Num()) * sizeof(VirtualClusterGpuRecord));
        uploadPool(m_GroupBuffer, ShaderBindingLayout::SSBO_VIRTUAL_GROUPS,
                   groups.GetData(), static_cast<sizet>(groups.Num()) * sizeof(VirtualGroupGpuRecord));

        // Geometry arenas (contents populated per page load).
        //
        // DYNAMIC_COPY, not DYNAMIC_DRAW: these are never written by the CPU. Page loads
        // fill them with glCopyNamedBufferSubData out of the persistent-mapped ring
        // (CopyThroughRing), so the GPU is both producer and consumer. Hinting DRAW made
        // NVIDIA place them for CPU-write access and log, every frame:
        //   "Buffer usage warning: ... the GPU is the primary producer and consumer ...
        //    GL_DYNAMIC_DRAW is inconsistent with this usage pattern. Try GL_DYNAMIC_COPY"
        u64 const vertexElements = static_cast<u64>(m_SlotVertexCapacity) * slotCount;

        // The baked lightmap uv2 tail (issue #867) — see MeshHasLightmapUVs in
        // the header for why it lives inside this buffer rather than getting a
        // binding. Allocated only when some registered mesh carries UV2, so an
        // unbaked scene's arena is byte-for-byte what it was before.
        const bool anyLightmapUVs = std::ranges::any_of(
            m_Entries, [](const MeshEntry& entry)
            { return entry.Valid && entry.HasLightmapUVs; });
        u64 const lightmapElements =
            anyLightmapUVs ? VirtualLightmapUVElementCount(static_cast<u32>(vertexElements)) : 0u;
        m_LightmapUVBaseElement = anyLightmapUVs ? static_cast<u32>(vertexElements) : 0u;

        // The skinning tails (issue #1150), allocated on the same all-or-nothing
        // rule and for the same reason — see VirtualSkinningPacking.h for the
        // arena layout. A scene with no skinned virtual mesh allocates exactly
        // what it did before.
        //
        // TWO tails, not one, because they are keyed differently: the skin
        // bindings are per VERTEX and therefore per SLOT (refilled by every page
        // load), while the per-cluster bone sets are per POOLED CLUSTER and
        // fully resident like the cluster records themselves — the cull must be
        // able to bound a cluster whether or not its page is in memory.
        const bool anySkinned = std::ranges::any_of(m_Entries, [](const MeshEntry& entry)
                                                    { return entry.Valid && entry.IsSkinned; });
        u64 const skinningElements =
            anySkinned ? VirtualSkinningElementCount(static_cast<u32>(vertexElements)) : 0u;
        m_SkinningBaseElement = anySkinned ? static_cast<u32>(vertexElements + lightmapElements) : 0u;
        u64 const clusterBoneElements = anySkinned ? static_cast<sizet>(m_PooledClusters.Num()) : 0u;
        m_ClusterBoneBaseElement =
            anySkinned ? static_cast<u32>(vertexElements + lightmapElements + skinningElements) : 0u;

        u64 const vertexArenaBytes =
            (vertexElements + lightmapElements + skinningElements + clusterBoneElements) * sizeof(VirtualGpuVertex);
        if (!m_VertexBuffer || m_VertexBuffer->GetSize() < vertexArenaBytes)
        {
            m_VertexBuffer = StorageBuffer::Create(static_cast<u32>(vertexArenaBytes),
                                                   ShaderBindingLayout::SSBO_VIRTUAL_VERTICES,
                                                   StorageBufferUsage::DynamicCopy);
        }
        u64 const indexArenaBytes = static_cast<u64>(m_SlotIndexCapacity) * slotCount * sizeof(u32);
        if (!m_IndexBuffer.IsValid())
        {
            m_IndexBuffer = RenderCommand::CreateBufferHandle();
        }
        RenderCommand::AllocateBufferStorage(m_IndexBuffer, indexArenaBytes, RHI::MemoryResidency::DeviceLocal);
        if (!m_Vao.IsValid())
        {
            m_Vao = RenderCommand::CreateVertexArrayHandle();
        }
        RenderCommand::SetVertexArrayIndexBuffer(m_Vao, m_IndexBuffer);

        // Persistent-mapped upload ring (fence-locked, #704). A failed create
        // (no device / mapping failure) degrades to direct uploads inside
        // CopyThroughRing, exactly as the old null-m_RingPtr path did.
        if (!m_UploadRing.IsCreated())
        {
            [[maybe_unused]] bool const ringCreated = m_UploadRing.Create(kUploadRingBytes);
        }

        // The per-cluster bone-set tail (issue #1150). Uploaded ONCE here, with
        // the pools, rather than per page load: the cull bounds a cluster
        // whether or not the cluster's geometry page is resident (that is the
        // whole point of the residency-clamped cut), so its bone set has to be
        // there unconditionally — and it is keyed by pooled cluster index, which
        // does not move.
        if (m_ClusterBoneBaseElement != 0 && !m_PooledClusters.IsEmpty())
        {
            static_assert(sizeof(VirtualGpuVertex) == kMaxClusterBones * sizeof(u32),
                          "one arena element must hold exactly one cluster's bone set");
            TArray<u32> boneStaging(static_cast<sizet>(m_PooledClusters.Num()) * kMaxClusterBones, kNoClusterBone);
            for (const MeshEntry& entry : m_Entries)
            {
                if (!entry.Valid || !entry.IsSkinned)
                {
                    continue; // a rigid part's clusters keep the all-sentinel fill
                }
                std::ranges::copy(entry.Packed.ClusterBoneRefs,
                                  boneStaging.begin() +
                                      static_cast<std::ptrdiff_t>(entry.ClusterBase) * kMaxClusterBones);
            }
            CopyThroughRing(m_VertexBuffer->GetRHIHandle(),
                            static_cast<u64>(m_ClusterBoneBaseElement) * sizeof(VirtualGpuVertex),
                            boneStaging.GetData(), static_cast<sizet>(boneStaging.Num()) * sizeof(u32));
        }

        // Residency reset: nothing resident, then load pinned pages (always) and
        // — when the budget fits everything — every page eagerly so the default
        // configuration has no pop-in.
        m_GroupStatesCpu = TArray<u32>(groups.Num(), 0u);
        for (PageRuntime& page : m_Pages)
        {
            page.Resident = false;
            page.SlotIndex = kNoSlot;
            page.LastUsedFrame = 0;
            page.LoadFailed = false;
        }
        bool const eager = (slotCount >= totalPages);
        for (u32 p = 0; p < static_cast<sizet>(m_Pages.Num()); ++p)
        {
            if (m_Pages[p].Pinned || eager)
            {
                // Synchronous, not async: a pinned page IS the fallback the asynchronous path
                // falls back to, and an eager configuration promises no pop-in. Neither has
                // anything coarser to render while a read is outstanding.
                (void)LoadPage(p, false);
            }
        }
        PublishPageStoreStats();

        auto const statesBytes = static_cast<u32>(static_cast<sizet>(m_GroupStatesCpu.Num()) * sizeof(u32));
        if (!m_GroupStatesBuffer || m_GroupStatesBuffer->GetSize() < statesBytes)
        {
            m_GroupStatesBuffer = StorageBuffer::Create(statesBytes,
                                                        ShaderBindingLayout::SSBO_VIRTUAL_GROUP_STATES,
                                                        StorageBufferUsage::DynamicCopy);
        }
        m_GroupStatesBuffer->SetData(m_GroupStatesCpu.GetData(), statesBytes, 0);

        // The group count just changed size, so any readback ring slot sized
        // for the old count would decode garbage next poll — drop the ring and
        // let ProcessResidency recreate it at the new size. Whatever it was
        // draining is moot: the buffer it read from no longer exists in this
        // shape, and this full publish above is already authoritative.
        DestroyResidencyReadbackSlots();
        m_DirtyResidencyGroups.Reset();

        m_PoolsDirty = false;

        OLO_CORE_TRACE("VirtualMeshRegistry: pools rebuilt — {} clusters, {} groups, {} pages ({} pinned), "
                       "{} slots x ({} verts / {} indices), {} resident, backing {}",
                       static_cast<sizet>(m_PooledClusters.Num()), static_cast<sizet>(groups.Num()), totalPages, pinnedPages,
                       slotCount, m_SlotVertexCapacity, m_SlotIndexCapacity, m_ResidencyStats.ResidentPages,
                       m_PageStore.IsOpen() ? "disk" : "memory");
        if (m_FailedPages > 0)
        {
            OLO_CORE_ERROR("VirtualMeshRegistry: {} of {} page(s) could not be read from the backing store "
                           "during the rebuild — that geometry stays at a coarser DAG cut for the rest of "
                           "the session (see VirtualResidencyStats::FailedPages)",
                           m_FailedPages, totalPages);
        }
    }

    void VirtualMeshRegistry::ProcessResidency()
    {
        OLO_PROFILE_FUNCTION();

        if (m_Pages.IsEmpty() || !m_GroupStatesBuffer || m_ResidencyProcessed)
        {
            return;
        }
        m_ResidencyProcessed = true;
        ++m_FrameCounter;
        PublishPageStoreStats();

        // Fully-resident configurations skip the readback entirely.
        if (m_ResidencyStats.ResidentPages == m_ResidencyStats.TotalPages)
        {
            return;
        }

        if (!EnsureResidencyReadbackSlots())
        {
            return;
        }

        CaptureResidencyStates();
        PollResidencyReadback();
        m_ResidencyStats.RequestReadbackSlotsInFlight = m_ResidencyReadbackSlotsInFlight;
        PublishPageStoreStats();
    }

    bool VirtualMeshRegistry::EnsureResidencyReadbackSlots()
    {
        auto const bytes = static_cast<u32>(static_cast<sizet>(m_GroupStatesCpu.Num()) * sizeof(u32));
        if (bytes == 0)
        {
            return false;
        }
        if (m_ResidencyReadbackBytes == bytes && m_ResidencyReadbackSlots[0].m_Buffer.IsValid())
        {
            return true;
        }

        DestroyResidencyReadbackSlots();
        for (ResidencyReadbackSlot& slot : m_ResidencyReadbackSlots)
        {
            slot.m_Buffer = RenderCommand::CreateBufferHandle();
            // DeviceToHost, not persistent-mapped: the RHI's persistent mapping
            // is WRITE-only (docs/agent-rules/gpu-readback-stats-channel.md
            // §3), so a readback goes through a device-to-host buffer +
            // glGetBufferSubData. What keeps this from stalling is the FENCE in
            // CaptureResidencyStates/PollResidencyReadback, not the mapping.
            RenderCommand::AllocateBufferStorage(slot.m_Buffer, bytes, RHI::MemoryResidency::DeviceToHost);
        }
        m_ResidencyReadbackBytes = bytes;
        m_NextResidencyReadbackSlot = 0;
        return true;
    }

    void VirtualMeshRegistry::DestroyResidencyReadbackSlots()
    {
        bool const deviceAlive = RenderCommand::IsDeviceAvailable();
        for (ResidencyReadbackSlot& slot : m_ResidencyReadbackSlots)
        {
            if (deviceAlive)
            {
                if (slot.m_Fence != 0)
                {
                    RenderCommand::DestroyFence(slot.m_Fence);
                }
                if (slot.m_Buffer.IsValid())
                {
                    RenderCommand::DeleteBuffer(slot.m_Buffer);
                }
            }
            slot = ResidencyReadbackSlot{};
        }
        m_ResidencyReadbackBytes = 0;
        m_NextResidencyReadbackSlot = 0;
        m_ResidencyReadbackSlotsInFlight = 0;
    }

    void VirtualMeshRegistry::CaptureResidencyStates()
    {
        // The cull dispatches OR request/touch bits into this buffer; make
        // those writes visible to the copy below.
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::BufferUpdate);

        ResidencyReadbackSlot& slot = m_ResidencyReadbackSlots[m_NextResidencyReadbackSlot];
        if (!slot.m_Pending && slot.m_Buffer.IsValid())
        {
            RenderCommand::CopyBufferSubData(m_GroupStatesBuffer->GetRHIHandle(), slot.m_Buffer, 0, 0,
                                             m_ResidencyReadbackBytes);
            slot.m_Fence = RenderCommand::CreateFence();
            if (slot.m_Fence == 0)
            {
                // A pending slot with a zero fence would never poll signaled,
                // permanently wedging this ring slot (mirrors
                // GPUReadbackStats::EndFrame's handling of the same case).
                // Leave the slot free and drop this capture rather than that.
                OLO_CORE_WARN("VirtualMeshRegistry: residency fence creation failed; dropping this capture");
            }
            else
            {
                slot.m_Pending = true;
                m_NextResidencyReadbackSlot = (m_NextResidencyReadbackSlot + 1u) % kResidencyReadbackSlots;
            }
        }
        // A full ring means every slot is still executing — skip the capture
        // and keep the newest retired snapshot instead of blocking on the
        // oldest.

        // Unconditional, including on the skipped-capture path (mirrors
        // TerrainVirtualTexture::CaptureFeedback). The copy above already has
        // whatever this word held; leaving the request/touch bits in place
        // instead of resetting them here would freeze LastUsedFrame at
        // "touched" forever for a page the camera turned away from frames ago
        // (nothing else clears them — the SlotCache LRU has no other signal),
        // corrupting eviction, and would make an abandoned request read as
        // permanently pending. Nothing is lost by resetting: THIS frame's cull
        // dispatch, which always runs right after ProcessResidency returns,
        // re-derives and re-asserts via atomicOr whatever is still actually
        // true — exactly the cadence the pre-#719 synchronous version had
        // (it republished resident-only bits at the end of every call).
        m_GroupStatesBuffer->SetData(m_GroupStatesCpu.GetData(),
                                     static_cast<u32>(static_cast<sizet>(m_GroupStatesCpu.Num()) * sizeof(u32)), 0);
    }

    void VirtualMeshRegistry::PollResidencyReadback()
    {
        u32 inFlight = 0;
        // One upload budget for the WHOLE call, not one per snapshot: several
        // slots can signal in the same frame (e.g. the GPU catching up after a
        // hitch), and a per-snapshot budget would let one call load up to
        // kResidencyReadbackSlots * m_MaxPageUploadsPerFrame pages — the exact
        // per-frame spike this cap exists to prevent, since each load stages
        // through the finite CopyThroughRing upload ring.
        u32 workBudget = m_MaxPageUploadsPerFrame;
        // OLDEST FIRST, not array order. m_NextResidencyReadbackSlot is the
        // slot the NEXT capture will use, so it is also the oldest one still
        // in flight; walking from there wraps the ring in ISSUE order. Array
        // order would let a wrapped ring apply an older snapshot after a newer
        // one already applied — residency decided from a camera pose that has
        // already moved on.
        for (u32 offset = 0; offset < kResidencyReadbackSlots; ++offset)
        {
            ResidencyReadbackSlot& slot =
                m_ResidencyReadbackSlots[(m_NextResidencyReadbackSlot + offset) % kResidencyReadbackSlots];
            if (!slot.m_Pending)
            {
                continue;
            }
            // Ask, never wait. IsFenceSignaled is a poll — no ClientWaitFence
            // anywhere in this path, ever: a slot the GPU has not finished
            // copying into is simply left for a later frame.
            if (!RenderCommand::IsFenceSignaled(slot.m_Fence))
            {
                ++inFlight;
                continue;
            }

            TArray<u32> gpuStates(static_cast<sizet>(m_GroupStatesCpu.Num()));
            RenderCommand::ReadBufferSubData(slot.m_Buffer, 0, m_ResidencyReadbackBytes, gpuStates.GetData());

            RenderCommand::DestroyFence(slot.m_Fence);
            slot.m_Fence = 0;
            slot.m_Pending = false;

            ApplyResidencySnapshot(gpuStates, workBudget);
        }
        m_ResidencyReadbackSlotsInFlight = inFlight;
    }

    void VirtualMeshRegistry::ApplyResidencySnapshot(const TArray<u32>& gpuStates, u32& workBudget)
    {
        // LRU touches first so this snapshot's loads cannot evict just-used pages.
        for (u32 g = 0; g < static_cast<sizet>(gpuStates.Num()); ++g)
        {
            if ((gpuStates[g] & kStateTouched) != 0u)
            {
                u32 const pageIndex = m_PageOfPooledGroup[g];
                if (pageIndex != kNoSlot)
                {
                    m_Pages[pageIndex].LastUsedFrame = m_FrameCounter;
                }
            }
        }

        for (u32 g = 0; g < static_cast<sizet>(gpuStates.Num()) && workBudget > 0; ++g)
        {
            if ((gpuStates[g] & kStateRequested) == 0u)
            {
                continue;
            }
            u32 const pageIndex = m_PageOfPooledGroup[g];
            if (pageIndex == kNoSlot || m_Pages[pageIndex].Resident || m_Pages[pageIndex].LoadFailed)
            {
                continue;
            }
            // Asynchronous (issue #1151). Loaded and Pending both spend budget; only a page
            // the cache had no slot for (or that can never load) does not, which is exactly
            // the pre-#1151 behaviour on the in-memory backing, where Pending cannot happen.
            //
            // Spending budget on Pending is the point: it bounds outstanding reads by what a
            // frame can absorb. Skipping on instead would walk the whole group array issuing
            // reads at loop speed, and the results would be discarded unread — see the comment
            // on this function's declaration for the measured numbers.
            switch (LoadPage(pageIndex, true))
            {
                case PageLoadResult::Loaded:
                case PageLoadResult::Pending:
                    --workBudget;
                    break;
                case PageLoadResult::NotLoaded:
                    break;
            }
        }

        // Publish exactly the groups LoadPage/OnResidencyEvicted touched above —
        // a single-word write per group, never a whole-array overwrite. The
        // snapshot this call just applied is already stale, for groups it did
        // NOT touch, against whatever the GPU has OR'd into them on frames
        // after the snapshot was captured; a whole-array republish would stomp
        // those live bits. A stale request/touch bit left on an untouched word
        // is harmless and self-heals (a still-missing page just stays
        // requested; a stale touch only makes LRU a little more conservative)
        // — see docs/agent-rules/gpu-readback-stats-channel.md §5 on why a
        // reserved/observed slot must never be handed back on a guess.
        //
        // Deduplicated: an eviction cascade (LoadPage's slot allocation can
        // evict a victim as a side effect) can push the same group in twice
        // within one call — harmless either way (last write wins, and it
        // always reads the current m_GroupStatesCpu value), but redundant.
        std::sort(m_DirtyResidencyGroups.begin(), m_DirtyResidencyGroups.end());
        m_DirtyResidencyGroups.SetNum(static_cast<i32>(std::unique(m_DirtyResidencyGroups.begin(), m_DirtyResidencyGroups.end()) - m_DirtyResidencyGroups.begin()), EAllowShrinking::No);
        for (u32 group : m_DirtyResidencyGroups)
        {
            u32 const value = m_GroupStatesCpu[group];
            m_GroupStatesBuffer->SetData(&value, sizeof(u32), group * static_cast<u32>(sizeof(u32)));
        }
        m_DirtyResidencyGroups.Reset();
    }

    void VirtualMeshRegistry::EnsureVisbuffer(u32 viewportWidth, u32 viewportHeight)
    {
        auto const visbufferBytes = viewportWidth * viewportHeight * 8u;
        if (visbufferBytes > 0 && (!m_VisbufferBuffer || m_VisbufferBuffer->GetSize() < visbufferBytes))
        {
            m_VisbufferBuffer = StorageBuffer::Create(visbufferBytes,
                                                      ShaderBindingLayout::SSBO_VIRTUAL_VISBUFFER,
                                                      StorageBufferUsage::DynamicCopy);
        }
        m_VisbufferWidth = viewportWidth;
        m_VisbufferHeight = viewportHeight;

        // Clear to "empty" (all bits set: farthest depth + sentinel payload)
        if (m_VisbufferBuffer)
        {
            u32 const clearValue = 0xFFFFFFFFu;
            RenderCommand::ClearBufferUInt(m_VisbufferBuffer->GetRHIHandle(), clearValue);
        }
    }

    VirtualCullStats VirtualMeshRegistry::ReadFrameCullStats() const
    {
        VirtualCullStats stats;
        if (m_FrameInstances.IsEmpty() || !m_ArgsBuffer)
            return stats;

        stats.InstanceCount = static_cast<u32>(m_FrameInstances.Num());
        // Both phase regions: [0, n) is phase 1, [n, 2n) is phase 2 (issue #682).
        TArray<VirtualDrawArgs> args(static_cast<sizet>(m_FrameInstances.Num()) * 2);
        auto const bytes = static_cast<u32>(static_cast<sizet>(args.Num()) * sizeof(VirtualDrawArgs));

        // Stage the args through a dedicated GL_DYNAMIC_READ buffer rather than reading
        // m_ArgsBuffer directly. m_ArgsBuffer is GL_DYNAMIC_COPY and must stay that way:
        // the GPU both writes it (the cull compute) and reads it every frame as the
        // glMultiDrawElementsIndirectCount GL_PARAMETER_BUFFER, so it has to live in video
        // memory. A CPU glGetNamedBufferSubData straight off it makes NVIDIA log "Analysis
        // of buffer object N usage indicates that CPU is consuming buffer object data. The
        // usage hint ... GL_DYNAMIC_COPY, is inconsistent with this usage pattern" (131188)
        // and then migrate the buffer VIDEO -> HOST (perf warning 131186) — permanently
        // slowing the indirect draws that read it.
        if (!m_ArgsReadback.IsValid() || m_ArgsReadbackBytes < bytes)
        {
            if (m_ArgsReadback.IsValid())
            {
                RenderCommand::DeleteBuffer(m_ArgsReadback);
                m_ArgsReadback = RHI::NullResource;
            }
            m_ArgsReadback = RenderCommand::CreateBufferHandle();
            RenderCommand::AllocateBufferStorage(m_ArgsReadback, bytes, RHI::MemoryResidency::DeviceToHost);
            m_ArgsReadbackBytes = bytes;
        }
        RenderCommand::CopyBufferSubData(m_ArgsBuffer->GetRHIHandle(), m_ArgsReadback, 0, 0, bytes);
        RenderCommand::ReadBufferSubData(m_ArgsReadback, 0, bytes, args.GetData());
        sizet const phaseStride = static_cast<sizet>(m_FrameInstances.Num());
        for (sizet i = 0; i < static_cast<sizet>(args.Num()); ++i)
        {
            const VirtualDrawArgs& a = args[i];
            bool const phase2 = i >= phaseStride;
            // Only phase 1 runs the DAG cut, so its tested/selected counters are
            // the frame's — phase 2 re-tests occlusion for an already-selected
            // subset and would double-count them.
            if (!phase2)
            {
                stats.TestedClusters += a.TestedCount;
                stats.CutSelected += a.CutSelected;
            }
            else
            {
                stats.Phase2Recovered += a.DrawCount + a.SwCount;
            }
            stats.HardwareDraws += a.DrawCount;
            stats.SoftwareRasterized += a.SwCount;
        }
        return stats;
    }

    void VirtualMeshRegistry::EnsureDebugTargets(u32 viewportWidth, u32 viewportHeight)
    {
        if (viewportWidth == 0 || viewportHeight == 0)
            return;

        if (!m_DebugColorTex.IsValid() || m_DebugWidth != viewportWidth || m_DebugHeight != viewportHeight)
        {
            if (m_DebugColorTex.IsValid())
                RenderCommand::DeleteTexture(m_DebugColorTex);
            if (m_DebugCountTex.IsValid())
                RenderCommand::DeleteTexture(m_DebugCountTex);

            // RGBA8 colour target — imageStore'd by both raster paths, imported
            // into the graph as "VirtualGeometryDebug", captured via MCP.
            m_DebugColorTex = RenderCommand::CreateTexture2DHandle(viewportWidth, viewportHeight,
                                                                   RHI::Format::RGBA8UNorm);
            RenderCommand::SetTextureFilter(m_DebugColorTex, RHI::Filter::Nearest, RHI::Filter::Nearest);

            // R32UI overdraw-count target — imageAtomicAdd'd per fragment, then
            // colorized into the colour target by VirtualDebugColorize.comp.
            m_DebugCountTex = RenderCommand::CreateTexture2DHandle(viewportWidth, viewportHeight,
                                                                   RHI::Format::R32UInt);
            RenderCommand::SetTextureFilter(m_DebugCountTex, RHI::Filter::Nearest, RHI::Filter::Nearest);

            m_DebugWidth = viewportWidth;
            m_DebugHeight = viewportHeight;
        }

        // Clear both targets for this frame (colour -> TRANSPARENT black, count -> 0).
        //
        // Alpha is the "a virtual fragment landed here" bit, and the viewport overlay
        // (VirtualDebugOverlay.glsl, composited at the end of DeferredLightingPass) depends on
        // it: it discards where alpha == 0 so the lit frame shows through, and replaces the
        // pixel where alpha == 1. Clearing to OPAQUE black — which this used to do — makes
        // every pixel look "written" and blacks out the entire viewport outside the virtual
        // geometry. Both writers set alpha = 1 exactly where they touch a pixel
        // (VirtualDebugViz.glsl's imageStore; VirtualDebugColorize.comp for a non-zero count).
        //
        // Nothing reads this alpha as colour: the debug capture target is inspected per-RGB.
        {
            constexpr glm::vec4 kTransparentBlack(0.0f);
            RenderCommand::ClearTextureFloat(m_DebugColorTex, 0, kTransparentBlack);
            RenderCommand::ClearTextureUInt(m_DebugCountTex, 0, 0u);
        }
    }

    void VirtualMeshRegistry::EnsureFrameBuffers()
    {
        auto const instanceCount = static_cast<u32>(m_FrameInstances.Num());
        // The bone-palette tail rides this buffer (issue #1150) — one palette
        // entry per element, in the same record layout, because a posed bone
        // needs exactly the three matrices a VirtualInstance carries and there
        // is no SSBO binding left to give it. See VirtualInstanceGpuRecord's
        // SkinBoneBase for the full reasoning.
        auto const instanceBytes =
            (instanceCount + m_BonePaletteElementCount) * static_cast<u32>(sizeof(VirtualInstanceGpuRecord));
        if (!m_InstanceBuffer || m_InstanceBuffer->GetSize() < instanceBytes)
        {
            m_InstanceBuffer = StorageBuffer::Create(std::max(instanceBytes, 1024u),
                                                     ShaderBindingLayout::SSBO_VIRTUAL_INSTANCES,
                                                     StorageBufferUsage::DynamicDraw);
        }

        // Two regions of everything the cull compacts into, one per occlusion
        // phase (issue #682). Phase 2 cannot append to phase 1's segment: the
        // phase-1 MDI has already read its parameter word and replayed its
        // commands by the time phase 2 runs, so a shared segment would make the
        // second replay re-issue every phase-1 draw. The phase-2 region starts at
        // a CPU-known fixed offset — cluster count for commands/visible, instance
        // count for args — which is what lets the second MDI name it without a
        // GPU readback. Each cluster is emitted by at most one phase, so the
        // second region is never more than a duplicate worst case.
        auto const commandBytes = m_TotalFrameClusterCount * 32u * 2u; // DrawElementsIndirectCommand stride
        if (!m_CommandBuffer || m_CommandBuffer->GetSize() < commandBytes)
        {
            m_CommandBuffer = StorageBuffer::Create(std::max(commandBytes, 1024u),
                                                    ShaderBindingLayout::SSBO_VIRTUAL_DRAW_COMMANDS,
                                                    StorageBufferUsage::DynamicCopy);
        }

        auto const argsBytes = instanceCount * static_cast<u32>(sizeof(VirtualDrawArgs)) * 2u;
        if (!m_ArgsBuffer || m_ArgsBuffer->GetSize() < argsBytes)
        {
            m_ArgsBuffer = StorageBuffer::Create(std::max(argsBytes, 2u * static_cast<u32>(sizeof(VirtualDrawArgs))),
                                                 ShaderBindingLayout::SSBO_VIRTUAL_DRAW_ARGS,
                                                 StorageBufferUsage::DynamicCopy);
        }

        auto const visibleBytes = m_TotalFrameClusterCount * static_cast<u32>(sizeof(VirtualVisibleCluster)) * 2u;
        if (!m_VisibleBuffer || m_VisibleBuffer->GetSize() < visibleBytes)
        {
            m_VisibleBuffer = StorageBuffer::Create(std::max(visibleBytes, 1024u),
                                                    ShaderBindingLayout::SSBO_VIRTUAL_VISIBLE,
                                                    StorageBufferUsage::DynamicCopy);
        }

        // Software-raster work list: 16-byte header + one record per cluster.
        // Shared by both phases — the SW rasterizer runs once, after phase 2, so
        // it consumes the union list in a single dispatch.
        auto const swListBytes = 16u + m_TotalFrameClusterCount * static_cast<u32>(sizeof(VirtualVisibleCluster));
        if (!m_SwListBuffer || m_SwListBuffer->GetSize() < swListBytes)
        {
            m_SwListBuffer = StorageBuffer::Create(std::max(swListBytes, 1024u),
                                                   ShaderBindingLayout::SSBO_VIRTUAL_SW_LIST,
                                                   StorageBufferUsage::DynamicCopy);
        }

        // Two-phase reject list: same shape as the SW list, one record per
        // cluster (each cluster gets exactly one phase-1 thread, so that is the
        // exact worst case — the shader still bounds-checks the append).
        auto const rejectBytes = 16u + m_TotalFrameClusterCount * static_cast<u32>(sizeof(VirtualVisibleCluster));
        if (!m_RejectListBuffer || m_RejectListBuffer->GetSize() < rejectBytes)
        {
            m_RejectListBuffer = StorageBuffer::Create(std::max(rejectBytes, 1024u),
                                                       ShaderBindingLayout::SSBO_VIRTUAL_REJECTED,
                                                       StorageBufferUsage::DynamicCopy);
        }
    }

    bool VirtualMeshRegistry::PrepareFrame(const glm::vec3& renderOrigin)
    {
        OLO_PROFILE_FUNCTION();

        if (m_FramePrepared)
        {
            return m_FramePreparedResult;
        }
        m_FramePrepared = true;
        m_FramePreparedResult = false;

        if (m_Submissions.IsEmpty())
        {
            return false;
        }

        if (m_PoolsDirty)
        {
            RebuildPools();
        }
        if (!m_ClusterBuffer)
        {
            return false; // no valid mesh has ever been registered
        }

        m_FrameInstances.Reset();
        m_FrameInstances.Reserve(static_cast<sizet>(m_Submissions.Num()));
        m_TotalFrameClusterCount = 0;

        // This frame's bone palettes, accumulated beside the instance records
        // and appended to the same upload as the buffer's tail (issue #1150).
        // Built here rather than in a second pass because the base an instance
        // records IS its position in this vector.
        TArray<VirtualInstanceGpuRecord> bonePalette;

        for (const VirtualMeshSubmission& submission : m_Submissions)
        {
            MeshParts const parts = FindParts(submission.Mesh);
            if (!parts.Valid)
            {
                continue;
            }

            // One bone palette per SUBMISSION, not per part (issue #1150).
            // Every part of a mesh is posed by the same skeleton, so appending
            // it once per part would store a 100-bone palette three times for a
            // three-submesh character and change nothing about the result.
            // Filled lazily by the first part that turns out to be skinned.
            constexpr u32 kNoPalette = 0xFFFFFFFFu;
            u32 submissionPaletteBase = kNoPalette;

            // One GPU instance PER PART. Each part is an independent DAG over one submesh, so
            // it gets its own cluster range and its own material — which is what makes a
            // multi-material mesh work with no shader change: the cull, the raster and the
            // material resolve already operate per instance.
            for (u32 partIndex = 0; partIndex < parts.Count; ++partIndex)
            {
                const MeshEntry& entry = m_Entries[parts.FirstEntry + partIndex];
                if (!entry.Valid)
                {
                    continue;
                }

                FrameInstance instance;
                // A submission always carries one material slot per part; fall back to the
                // first if a caller ever under-fills it rather than reading out of bounds.
                instance.MaterialDataIndex =
                    partIndex < static_cast<sizet>(submission.MaterialDataIndices.Num())
                        ? submission.MaterialDataIndices[partIndex]
                        : (submission.MaterialDataIndices.IsEmpty() ? 0u : submission.MaterialDataIndices[0]);
                bool const partAlphaMasked = partIndex < static_cast<sizet>(submission.PartAlphaMasked.Num()) &&
                                             submission.PartAlphaMasked[partIndex] != 0u;

                // ── AlphaMode::Blend is NOT representable in the virtual path (issue #629) ──
                // The classic path (Renderer3DDrawHelpers::BuildRenderState) enables GL_BLEND
                // and disables depth-write for MaterialFlag::Blend. Virtual geometry rasterizes
                // into the DEFERRED G-Buffer, which stores one opaque surface per pixel and has
                // nowhere to put a blended fragment — the pass forces glDepthMask(GL_TRUE) +
                // glDisable(GL_BLEND) for every instance, so a Blend part was written into the
                // G-Buffer FULLY OPAQUE. Drawing it wrong is worse than not drawing it, so skip
                // it and say so, once per mesh (this runs every frame).
                const bool partBlended =
                    partIndex < static_cast<sizet>(submission.MaterialDataIndices.Num()) &&
                    FrameDataBufferManager::Get()
                            .GetMaterialData(static_cast<u16>(submission.MaterialDataIndices[partIndex]))
                            .alphaMode == static_cast<i32>(AlphaMode::Blend);
                RendererSupport::Request supportRequest;
                supportRequest.GeometryFamily = submission.IsSkinned()
                                                    ? RendererSupport::Geometry::VirtualSkinned
                                                    : RendererSupport::Geometry::VirtualStatic;
                supportRequest.SurfaceClosure = partBlended ? RendererSupport::Closure::Blended
                                                            : (partAlphaMasked ? RendererSupport::Closure::Masked
                                                                               : RendererSupport::Closure::Opaque);
                supportRequest.ShadowTechnique = submission.CastShadows
                                                     ? RendererSupport::Shadow::Raster
                                                     : RendererSupport::Shadow::None;
                const auto support = RendererSupport::Evaluate(
                    supportRequest, RendererSupport::Capabilities{ .MaxSamples = 1 });
                if (support.Status == RendererSupport::Outcome::Unsupported)
                {
                    if (m_BlendRejectionWarned.insert(static_cast<u64>(submission.Mesh)).second)
                    {
                        OLO_CORE_WARN("VirtualMeshRegistry: mesh asset {} part {} is unsupported in the "
                                      "virtualized-geometry path ({}) — the part is SKIPPED. "
                                      "Use a classic MeshComponent for unsupported material/geometry combinations.",
                                      static_cast<u64>(submission.Mesh), partIndex, RendererSupport::ToString(support.Why));
                    }
                    continue;
                }

                // Alpha-masked parts do NOT cast shadows, matching the classic path
                // (Scene.cpp's MeshComponent/ModelComponent loops): the shared shadow-depth
                // shader never samples the albedo alpha, so a cutout leaf card would project
                // as a SOLID quad silhouette instead of a leaf.
                instance.CastShadows = submission.CastShadows &&
                                       support.Why != RendererSupport::Reason::VirtualMaskedShadowMissing;
                instance.TwoSided = partIndex < static_cast<sizet>(submission.PartTwoSided.Num()) &&
                                    submission.PartTwoSided[partIndex] != 0u;
                instance.MeshletCompatible = entry.MeshletCompatible;

                const u32 linkIndex = partIndex < static_cast<u32>(submission.PartDrawLinks.Num())
                                          ? submission.PartDrawLinks[partIndex]
                                          : GPUSceneDrawLinkNone;
                GPUSceneRasterPose pose;
                if (submission.PartDrawLinks.IsEmpty())
                {
                    // A direct registry submission outside a Scene starts static.
                    glm::mat4 model = submission.Transform;
                    model[3] -= glm::vec4(renderOrigin, 0.0f);
                    pose = { model, model };
                }
                else if (!ReadGPUSceneRasterPose(Renderer3D::GetGPUSceneDrawLink(linkIndex), GPUSceneGeometryKind::VirtualTriangles,
                                                 Renderer3D::GetGPUScene().GetRenderOrigin() - renderOrigin, pose))
                {
                    OLO_CORE_ERROR("Virtual mesh {} part {} has an unresolved draw link", static_cast<u64>(submission.Mesh), partIndex);
                    continue;
                }

                // Degenerate (zero-scale) transforms would poison the projected-error
                // math with 0 * FLT_MAX = NaN — nothing would be visible anyway.
                f32 const scaleX = glm::length(glm::vec3(pose.Current[0]));
                f32 const scaleY = glm::length(glm::vec3(pose.Current[1]));
                f32 const scaleZ = glm::length(glm::vec3(pose.Current[2]));
                f32 const maxScale = MaxStretch(pose.Current); // no column is a bound for a sheared pose
                f32 const minScale = std::min({ scaleX, scaleY, scaleZ });
                if (!(minScale > 1e-12f))
                {
                    continue;
                }

                VirtualInstanceGpuRecord& gpu = instance.Gpu;
                gpu = VirtualInstanceGpuRecord{ pose.Current, pose.Previous };
                gpu.NormalMatrix = glm::mat4(glm::transpose(glm::inverse(glm::mat3(gpu.Transform))));
                gpu.ClusterBase = entry.ClusterBase;
                gpu.ClusterCount = static_cast<u32>(entry.Packed.Clusters.Num());
                gpu.GroupBase = entry.GroupBase;
                gpu.EntityID = submission.EntityID;
                gpu.ErrorThresholdPixels = submission.ErrorThresholdPixels;
                // Baked lightmap atlas region (issue #867). Per instance, not
                // per part: one VirtualMeshComponent is one MeshSource and so
                // one unwrap and one region, and the software-raster resolve
                // reaches its surface through the instance index rather than
                // through a draw call.
                gpu.LightmapScaleOffset = submission.LightmapScaleOffset;
                gpu.CommandBase = m_TotalFrameClusterCount;

                // ── Skinning (issue #1150) ───────────────────────────────────
                //
                // Gated on BOTH the submission carrying a palette and this
                // PART's cook carrying a skinning payload. They can disagree:
                // the DAG is cooked the first time the mesh is registered while
                // the palette comes from the live skeleton, so a mesh cooked by
                // a builder that predates #1150 has no bindings at all.
                // Deforming that part's BOUNDS while its vertices stay rigid is
                // geometry sliding out of its own culling volume, which flickers
                // rather than failing — so the part renders rigid instead, and
                // the warn-once below says why.
                if (submission.IsSkinned() && entry.IsSkinned)
                {
                    if (submissionPaletteBase == kNoPalette)
                    {
                        submissionPaletteBase = static_cast<u32>(bonePalette.Num());
                        // Bone velocity degrades to "no motion" rather than to a
                        // mismatched pairing when the two sets disagree in length.
                        const bool usePrev = submission.PrevBoneMatrices.Num() == submission.BoneMatrices.Num();
                        for (sizet b = 0; b < static_cast<sizet>(submission.BoneMatrices.Num()); ++b)
                        {
                            const VirtualInstanceGpuRecord paletteEntry{
                                submission.BoneMatrices[b], usePrev ? submission.PrevBoneMatrices[b] : submission.BoneMatrices[b]
                            };
                            // NormalMatrix is left at identity and unread: the
                            // shared deformation producer derives the deformed
                            // normal from the blended skin matrix, as every
                            // other skinned consumer does (issue #1226), so a
                            // per-bone inverse-transpose would be a second
                            // answer to a question that already has one — and
                            // an inverse per bone per frame to compute it.
                            bonePalette.Add(paletteEntry);
                        }
                    }

                    gpu.Flags |= VirtualInstanceGpuRecord::kFlagSkinned;
                    instance.PoseMoved =
                        submission.PrevBoneMatrices.Num() != submission.BoneMatrices.Num() ||
                        std::memcmp(submission.BoneMatrices.GetData(), submission.PrevBoneMatrices.GetData(),
                                    static_cast<sizet>(submission.BoneMatrices.Num()) * sizeof(glm::mat4)) != 0;
                    // RELATIVE to the tail here; rebased to an absolute element
                    // index below, once the instance count is final.
                    gpu.SkinBoneBase = submissionPaletteBase;
                    gpu.SkinBoneCount = static_cast<u32>(submission.BoneMatrices.Num());
                    gpu.SkinClusterBoneBase = m_ClusterBoneBaseElement + entry.ClusterBase;
                    // The MAX over both poses, not the current one alone.
                    //
                    // This single scalar pads the instance's PrevBounds as well
                    // as its current bounds, and the previous pose can have
                    // displaced further — a character that just lowered its arm
                    // moved more last frame than this one. Padding the previous
                    // bounds by the current pose's bound then under-covers the
                    // old silhouette, which is exactly what shadow-page
                    // invalidation needs: it would leave the pages that arm
                    // swept through holding a stale caster. It also feeds the
                    // cull's previous-pose fallback sphere for a cluster whose
                    // bone set did not fit.
                    const auto& effectivePrevPalette =
                        submission.PrevBoneMatrices.Num() == submission.BoneMatrices.Num()
                            ? submission.PrevBoneMatrices
                            : submission.BoneMatrices;
                    gpu.SkinBoundsPadding =
                        std::max(SkinDisplacementBound({ entry.Packed.BoneBounds.GetData(), static_cast<sizet>(entry.Packed.BoneBounds.Num()) }, { submission.BoneMatrices.GetData(), static_cast<sizet>(submission.BoneMatrices.Num()) }),
                                 SkinDisplacementBound({ entry.Packed.BoneBounds.GetData(), static_cast<sizet>(entry.Packed.BoneBounds.Num()) }, { effectivePrevPalette.GetData(), static_cast<sizet>(effectivePrevPalette.Num()) }));

                    // The group ERROR scale, applied to the THRESHOLD instead of
                    // to the errors. A bone that stretches its vertices by s
                    // stretches the surface deviation a coarse LOD stands in for
                    // by at most s as well, so every group error should scale by
                    // the largest s in the palette. Both cut rules compare a
                    // projected error against this threshold and the projection
                    // is linear in the error, so dividing the threshold once on
                    // the CPU is EXACTLY multiplying every error on the GPU —
                    // for no new field in a record whose lanes are spoken for,
                    // and no arithmetic in the cull's hot loop.
                    f32 const errorScale = SkinMaxBoneScale({ submission.BoneMatrices.GetData(), static_cast<sizet>(submission.BoneMatrices.Num()) });
                    if (errorScale > 1.0f)
                    {
                        // Floored rather than clamped at the scale: below a
                        // hundredth of a pixel every finite group error is over
                        // the threshold, so the cut is already the finest the
                        // DAG has and going lower cannot refine it further.
                        gpu.ErrorThresholdPixels = std::max(gpu.ErrorThresholdPixels / errorScale, 0.01f);
                    }
                }
                // No `else` warning here. A part that is not skinned inside a
                // skinned submission is the ORDINARY case now that MeshIsSkinned
                // is per-mesh-any rather than per-mesh-all (an unweighted prop
                // submesh), so warning would fire on healthy assets every frame.
                // The condition actually worth reporting — a palette published
                // for a mesh whose cook carries no skinning at ALL — is a stale
                // cook, and it is caught in Renderer3D::SubmitVirtualMesh, which
                // is the place that can still tell the difference.

                // Conservative world-space sphere scaling + cone validity
                gpu.MaxScale = maxScale;
                // NOT reset to 0 here: the skinning block above may already have
                // set kFlagSkinned, and `gpu` is a freshly default-constructed
                // record per part, so a reset would only ever destroy that.
                if ((maxScale / minScale) < 1.01f)
                {
                    gpu.Flags |= VirtualInstanceGpuRecord::kFlagUniformScale;
                }
                if (partAlphaMasked)
                {
                    gpu.Flags |= VirtualInstanceGpuRecord::kFlagAlphaMasked;
                }
                // Two-sidedness has to reach the GPU as well as the CPU draw loop: the cull's
                // normal-cone rejection and the software rasterizer's backface cull both need
                // to know (see VirtualInstanceGpuRecord::kFlagTwoSided).
                if (instance.TwoSided)
                {
                    gpu.Flags |= VirtualInstanceGpuRecord::kFlagTwoSided;
                }

                // Render-origin-relative world AABB (issue #1149), for both this
                // pose and the previous one. Transforming the eight corners is
                // exact for an affine transform, unlike scaling the local extent
                // by MaxScale, which over-estimates badly under rotation.
                instance.CasterKey = (static_cast<u64>(static_cast<u32>(gpu.EntityID)) << 32) |
                                     static_cast<u64>(gpu.ClusterBase);
                instance.HasBounds = entry.HasBounds;
                if (entry.HasBounds)
                {
                    // The part's LOCAL bounds were computed from the REST-POSE
                    // cluster spheres at registration, so a deforming instance
                    // needs the same conservative padding its group spheres get
                    // (issue #1150) — applied in OBJECT space, before the
                    // transform, which is where SkinBoundsPadding is measured.
                    //
                    // Both consumers would fail silently without it: the VSM
                    // route would skip a clip level a raised arm reaches into,
                    // and shadow-page invalidation would leave the pages that
                    // arm moved through holding a stale silhouette.
                    glm::vec3 const localMin = entry.LocalBoundsMin - glm::vec3(gpu.SkinBoundsPadding);
                    glm::vec3 const localMax = entry.LocalBoundsMax + glm::vec3(gpu.SkinBoundsPadding);
                    TransformedBounds(gpu.Transform, localMin, localMax, instance.BoundsMin, instance.BoundsMax);
                    TransformedBounds(gpu.PrevTransform, localMin, localMax, instance.PrevBoundsMin,
                                      instance.PrevBoundsMax);
                }

                m_TotalFrameClusterCount += gpu.ClusterCount;
                m_FrameInstances.Add(instance);
            }
        }

        if (m_FrameInstances.IsEmpty())
        {
            m_BonePaletteBaseElement = 0;
            m_BonePaletteElementCount = 0;
            return false;
        }

        // The palette tail starts where the instance records end, which is only
        // knowable now — hence the two steps: the loop above recorded a base
        // RELATIVE to the tail, and this rebases it to the absolute element the
        // shader indexes with.
        m_BonePaletteBaseElement = static_cast<u32>(m_FrameInstances.Num());
        m_BonePaletteElementCount = static_cast<u32>(bonePalette.Num());
        for (FrameInstance& instance : m_FrameInstances)
        {
            if (instance.Gpu.SkinBoneCount != 0)
            {
                instance.Gpu.SkinBoneBase += m_BonePaletteBaseElement;
            }
        }

        EnsureFrameBuffers();

        TArray<VirtualInstanceGpuRecord> gpuRecords;
        gpuRecords.Reserve(static_cast<sizet>(m_FrameInstances.Num()) + static_cast<sizet>(bonePalette.Num()));
        for (const FrameInstance& instance : m_FrameInstances)
        {
            gpuRecords.Add(instance.Gpu);
        }
        // One upload, not two: the tail is part of the same array, so appending
        // here keeps the two regions contiguous by construction rather than by
        // two offsets that could drift apart.
        gpuRecords.Append(bonePalette);
        m_InstanceBuffer->SetData(gpuRecords.GetData(),
                                  static_cast<u32>(static_cast<sizet>(gpuRecords.Num()) * sizeof(VirtualInstanceGpuRecord)), 0);

        // Zero this frame's draw counts + stats before the cull dispatches —
        // BOTH phase regions (issue #682).
        TArray<VirtualDrawArgs> const zeroArgs(static_cast<sizet>(m_FrameInstances.Num()) * 2);
        m_ArgsBuffer->SetData(zeroArgs.GetData(),
                              static_cast<u32>(static_cast<sizet>(zeroArgs.Num()) * sizeof(VirtualDrawArgs)), 0);

        // Zero the software-raster + two-phase reject list headers (Count + padding)
        u32 const zeroHeader[4] = { 0, 0, 0, 0 };
        m_SwListBuffer->SetData(zeroHeader, sizeof(zeroHeader), 0);
        m_RejectListBuffer->SetData(zeroHeader, sizeof(zeroHeader), 0);

        m_FramePreparedResult = true;
        return true;
    }

    void VirtualMeshRegistry::Shutdown()
    {
        m_ClusterBuffer = nullptr;
        m_GroupBuffer = nullptr;
        m_GroupStatesBuffer = nullptr;
        m_VertexBuffer = nullptr;
        m_LightmapUVBaseElement = 0;
        m_SkinningBaseElement = 0;
        m_ClusterBoneBaseElement = 0;
        m_BonePaletteBaseElement = 0;
        m_BonePaletteElementCount = 0;
        m_InstanceBuffer = nullptr;
        m_CommandBuffer = nullptr;
        m_ArgsBuffer = nullptr;
        m_VisibleBuffer = nullptr;
        m_SwListBuffer = nullptr;
        m_RejectListBuffer = nullptr;
        m_VisbufferBuffer = nullptr;
        m_VisbufferWidth = 0;
        m_VisbufferHeight = 0;
        if (m_ArgsReadback.IsValid())
        {
            RenderCommand::DeleteBuffer(m_ArgsReadback);
            m_ArgsReadback = RHI::NullResource;
            m_ArgsReadbackBytes = 0;
        }
        m_UploadRing.Destroy();
        DestroyResidencyReadbackSlots();
        m_DirtyResidencyGroups.Reset();
        if (m_Vao.IsValid())
        {
            RenderCommand::DeleteVertexArray(m_Vao);
            m_Vao = RHI::NullResource;
        }
        if (m_IndexBuffer.IsValid())
        {
            RenderCommand::DeleteBuffer(m_IndexBuffer);
            m_IndexBuffer = RHI::NullResource;
        }
        if (m_DebugColorTex.IsValid())
        {
            RenderCommand::DeleteTexture(m_DebugColorTex);
            m_DebugColorTex = RHI::NullResource;
        }
        if (m_DebugCountTex.IsValid())
        {
            RenderCommand::DeleteTexture(m_DebugCountTex);
            m_DebugCountTex = RHI::NullResource;
        }
        m_DebugWidth = 0;
        m_DebugHeight = 0;
        m_Entries.Reset();
        m_EntryLookup.clear();
        m_BlendRejectionWarned.clear();
        m_Submissions.Reset();
        m_FrameInstances.Reset();
        m_Pages.Reset();
        m_PageOfPooledGroup.Reset();
        m_PooledClusters.Reset();
        m_GroupStatesCpu.Reset();
        m_SlotCache.Destroy();
        // Joins the IO workers and deletes the spill file. Must happen while the entries that
        // reference it are being torn down, not later: a worker still reading would otherwise
        // outlive the registry that owns the store.
        m_PageStore.Close();
        m_FailedPages = 0;
        m_ResidencyStats = {};
        m_FrameCounter = 0;
        m_PoolsDirty = false;
    }
} // namespace OloEngine
