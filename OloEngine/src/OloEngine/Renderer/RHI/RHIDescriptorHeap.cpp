#include "OloEnginePCH.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Renderer/RHI/RHIDescriptorHeap.h"

#include "OloEngine/Renderer/RHI/RHIResourceRegistry.h"
#include "OloEngine/Renderer/Shader.h"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <utility>

namespace OloEngine::RHI
{
    auto DescriptorHeap::Get() -> DescriptorHeap&
    {
        // Leaked for the same reason ResourceRegistry::Get() is: a view can be
        // destroyed during static destruction, and unregistering into a
        // destroyed heap would be a use-after-free of the very thing meant to
        // make lifetimes checkable.
        static DescriptorHeap* s_Instance = new DescriptorHeap();
        return *s_Instance;
    }

    auto DescriptorHeap::PoisonDescriptorLocked(ViewUsage usage, NullSamplerKind kind,
                                                Format storageFormat) const -> u64
    {
        // The backend's real, resident, sampleable null descriptor. Zero is NOT
        // a safe substitute: sampling an invalid bindless handle is undefined
        // behaviour, so an instrument built on it would be reporting driver luck.
        if (m_Backend == nullptr)
        {
            return 0u;
        }
        // An image handle carries a FORMAT, not a sampler target, so the two kinds
        // of null are asked for differently.
        return usage == ViewUsage::Storage ? m_Backend->NullStorageDescriptor(storageFormat)
                                           : m_Backend->NullDescriptor(usage, kind);
    }

    void DescriptorHeap::Initialize(const HeapDesc& desc, IDescriptorHeapBackend* backend)
    {
        const std::lock_guard lock(m_Mutex);

        // Re-initialising must retire everything first, or a view minted against
        // the previous device stays structurally valid and resolves into the new
        // one's slots — the recycled-name hazard, one level up.
        for (u32 index = 0u; index < static_cast<u32>(m_Slots.Num()); ++index)
        {
            if (m_Slots[index].Live)
            {
                ReleaseSlotLocked(index, /*publishPoison=*/true);
            }
        }

        m_Desc = desc;
        m_Backend = backend;
        m_PersistentCapacity = desc.ResourceSlotCapacity;
        m_TransientCapacity = desc.FrameTransientRingSlots;
        m_TransientFrames = std::max(desc.FrameTransientRingFrames, 1u);
        m_TransientFrame = 0u;

        // WIDENED, because the reserved-null block below is gated on
        // m_PersistentCapacity rather than on `total`. If this arithmetic wrapped,
        // a heap with a large persistent capacity would size m_Mirror to the
        // wrapped value, pass that gate, and write offsets 0..9 out of bounds.
        // The multiplication makes wrapping cheaper to reach than the plain sum it
        // replaced, so reject it rather than rely on callers passing sane sizes.
        const u64 requestedTotal =
            static_cast<u64>(m_PersistentCapacity) + static_cast<u64>(m_TransientCapacity) * m_TransientFrames;
        if (requestedTotal > static_cast<u64>(std::numeric_limits<u32>::max()))
        {
            // Capacity 0 lands in the existing "too small to hold its own
            // invariants" path below, which refuses to enable the heap — the
            // honest answer here too, and louder than a wrapped allocation.
            OLO_CORE_ERROR("[DescriptorHeap] refusing to initialise: {} persistent + {} transient x {} frames "
                           "overflows a u32 slot index ({} slots requested)",
                           m_PersistentCapacity, m_TransientCapacity, m_TransientFrames, requestedTotal);
            m_PersistentCapacity = 0u;
            m_TransientCapacity = 0u;
            m_TransientFrames = 1u;
        }

        const u32 total = static_cast<u32>(m_PersistentCapacity) + m_TransientCapacity * m_TransientFrames;

        // PRESERVE THE GENERATION COUNTERS. The retire loop above advanced each
        // one precisely so a handle minted against the previous device cannot
        // resolve into the new one — and `assign(total, ViewSlot{})` would throw
        // that away, resetting every generation to 0 so the first CreateView
        // hands out generation 1 again and a stale ViewHandle{N, 1} validates.
        // Re-initialisation is exactly when the guarantee matters most.
        TArray<u32> survivingGenerations;
        survivingGenerations.Reserve(m_Slots.Num());
        for (const ViewSlot& slot : m_Slots)
        {
            survivingGenerations.Add(slot.Generation);
        }

        m_Slots.Init(ViewSlot{}, static_cast<i32>(total));
        for (u32 index = 0u; index < total && index < static_cast<u32>(survivingGenerations.Num()); ++index)
        {
            m_Slots[index].Generation = survivingGenerations[index];
        }

        m_Mirror.Init(backend != nullptr ? backend->NullDescriptor(ViewUsage::Sampled, NullSamplerKind::Texture2D) : 0u, static_cast<i32>(total));

        // The two reserved nulls, written into the mirror and marked dirty so the
        // first Flush() publishes them. The backend prefills its whole buffer with
        // the SAMPLED null at Initialize (an unwritten GPU buffer is undefined,
        // not zero — the bug that passed alone and failed in the full suite), so
        // without this the storage null slot would hold a sampler handle and every
        // cleared image binding would be undefined behaviour rather than black.
        // m_PersistentCapacity, NOT total. The reserved nulls live at the FRONT of
        // the heap, and the transient ring starts at m_PersistentCapacity (see the
        // cursor arithmetic in CreateViewLocked). A configuration whose persistent
        // region is smaller than the reserved block would therefore hand the typed
        // null slots out as transient allocations and overwrite them — `total` is
        // large enough to pass the check while the slots are not actually reserved.
        //
        // AND IT COMPARES AGAINST kFirstAllocatableHeapSlot, not against the last
        // named null. Testing `> kNullArrayShadowHeapOffset` was correct only while
        // that was the final reserved slot; once the per-format storage nulls took
        // 5..9 the same test admitted capacities 5-9, which reserve part of the
        // block and hand the rest out. The floor constant is the block's size by
        // definition, so comparing against it cannot fall out of date again.
        //
        // SKIPPING THE WRITES IS NOT ENOUGH ON ITS OWN — see the m_Initialized
        // assignment below, which consumes this same flag. A heap that stayed
        // ENABLED with the block unwritten would still hand every unset input a
        // null OFFSET (RHI::NullOffsetForSamplerKind answers 0..9 unconditionally),
        // and those indices would address either an ordinary persistent view or,
        // past m_PersistentCapacity, the transient ring — so the "null" a shader
        // samples would be whatever view landed there this frame. Refusing to
        // enable is the only honest answer to a heap too small to hold its own
        // invariants.
        const bool reservedNullBlockFits = m_PersistentCapacity >= kFirstAllocatableHeapSlot;
        if (backend != nullptr && reservedNullBlockFits)
        {
            m_Mirror[kNullHeapOffset] = backend->NullDescriptor(ViewUsage::Sampled, NullSamplerKind::Texture2D);
            m_Mirror[kNullStorageHeapOffset] = backend->NullStorageDescriptor(Format::R32Float);
            // One per SAMPLER TYPE — a shader constructing samplerCube /
            // sampler2DArray / sampler2DArrayShadow from a null offset must find a
            // descriptor of that target, or the read is undefined rather than
            // black (issue #691).
            m_Mirror[kNullCubeHeapOffset] = backend->NullDescriptor(ViewUsage::Sampled, NullSamplerKind::Cube);
            m_Mirror[kNullArrayHeapOffset] =
                backend->NullDescriptor(ViewUsage::Sampled, NullSamplerKind::Texture2DArray);
            m_Mirror[kNullArrayShadowHeapOffset] =
                backend->NullDescriptor(ViewUsage::Sampled, NullSamplerKind::Texture2DArrayShadow);
            // One reserved null image per declared format — the format axis of the
            // same rule. A cleared r32ui binding pointing at the R32F null loads
            // through a disagreeing layout qualifier, which is undefined.
            m_Mirror[kNullStorageRGBA32FHeapOffset] = backend->NullStorageDescriptor(Format::RGBA32Float);
            m_Mirror[kNullStorageR8HeapOffset] = backend->NullStorageDescriptor(Format::R8UNorm);
            m_Mirror[kNullStorageRGBA16FHeapOffset] = backend->NullStorageDescriptor(Format::RGBA16Float);
            m_Mirror[kNullStorageRGBA8HeapOffset] = backend->NullStorageDescriptor(Format::RGBA8UNorm);
            m_Mirror[kNullStorageR32UIHeapOffset] = backend->NullStorageDescriptor(Format::R32UInt);
        }

        m_PersistentFreeList.Reset();
        m_PersistentFreeList.Reserve(m_PersistentCapacity);
        // Descending, so the first allocations come off the front of the heap in
        // ascending order. Purely a debuggability choice: a capture that shows
        // "the shadow atlas is offset 3" every run is worth more than one where
        // the offsets shuffle between runs.
        //
        // SLOTS 0 AND 1 ARE NEVER ALLOCATED. They are the null descriptors —
        // sampled and storage — permanently poisoned, and they exist because
        // "unbind" does not survive the translation to a heap. A slot-based pass
        // clears an input by binding a null texture; under the heap there is
        // nothing to bind — the OFFSET is what the shader reads, and leaving it
        // alone would keep sampling the previous frame's texture through a
        // perfectly valid offset. Writing the matching null offset instead gives
        // that call site somewhere honest to point. (ToneMapRenderPass does
        // exactly this with RHI::NullResource, which is how the hazard was found.)
        //
        // TWO of them, not one, because a null is per DESCRIPTOR KIND: building an
        // `image2D` out of a sampler handle is undefined in exactly the way
        // building one out of zero is, so a single reserved slot would have moved
        // the storage-image failure from "stale read" to "undefined" rather than
        // fixing it.
        for (u32 index = m_PersistentCapacity; index > kFirstAllocatableHeapSlot; --index)
        {
            m_PersistentFreeList.Add(index - 1u);
        }

        m_TransientCursor = 0u;
        m_FrameResetHolders = 0u;
        m_FrameResetPending = false;
        m_HeldOverflowReported = false;
        m_TransientFrame = 0u;
        m_SamplerSlots.Reset();
        m_ViewsByResource.clear();
        m_PersistentViewCache.clear();
        m_DirtyFirst = 0u;
        m_DirtyLast = 0u;
        if (backend != nullptr && m_PersistentCapacity >= kFirstAllocatableHeapSlot)
        {
            // Publish the two reserved nulls on the first Flush(). They are the
            // only slots the allocator never touches, so nothing else would ever
            // mark them dirty.
            m_DirtyFirst = kNullHeapOffset;
            m_DirtyLast = kFirstAllocatableHeapSlot;
        }

        ++m_InitEpoch;

        m_Stats = Stats{};
        m_Stats.PersistentCapacity = m_PersistentCapacity;
        m_Stats.TransientCapacity = m_TransientCapacity;

        m_Initialized = (backend != nullptr) && total > 0u && reservedNullBlockFits;

        if ((backend != nullptr) && total > 0u && !reservedNullBlockFits)
        {
            OLO_CORE_ERROR("[RHI] Descriptor heap REFUSED: ResourceSlotCapacity {} is below the {} reserved null "
                           "slots. A heap that cannot reserve its own nulls hands their offsets out as ordinary "
                           "views, so every unset shader input would sample a live texture instead of black.",
                           m_PersistentCapacity, kFirstAllocatableHeapSlot);
        }

        // The toggle defaults from the environment so an A/B capture needs no
        // rebuild, and defaults OFF so that a machine without the extension —
        // and every headless test — takes the slot-based path it always took.
        m_Enabled = m_Initialized && backend->IsBindlessSupported() && Levers::BindlessDescriptorHeap();

        if (m_Initialized)
        {
            OLO_CORE_INFO("[RHI] Descriptor heap initialised: {} persistent + {} transient slots, "
                          "bindless {}, poison {}",
                          m_PersistentCapacity, m_TransientCapacity,
                          m_Enabled ? "ENABLED" : (backend->IsBindlessSupported() ? "available (off)" : "UNSUPPORTED"),
                          m_Desc.PoisonOnFree ? "on" : "off");
        }
    }

    void DescriptorHeap::Shutdown()
    {
        const std::lock_guard lock(m_Mutex);

        for (u32 index = 0u; index < static_cast<u32>(m_Slots.Num()); ++index)
        {
            if (m_Slots[index].Live)
            {
                ReleaseSlotLocked(index, /*publishPoison=*/true);
            }
        }

        ++m_InitEpoch;
        m_Initialized = false;
        m_Enabled = false;
        m_Backend = nullptr;
        m_Slots.Reset();
        m_Mirror.Reset();
        m_PersistentFreeList.Reset();
        m_SamplerSlots.Reset();
        m_ViewsByResource.clear();
        m_PersistentViewCache.clear();
        m_TransientCursor = 0u;
        m_FrameResetHolders = 0u;
        m_FrameResetPending = false;
        m_HeldOverflowReported = false;
        m_TransientFrame = 0u;
        m_DirtyFirst = 0u;
        m_DirtyLast = 0u;
        m_Stats.PersistentLive = 0u;
        m_Stats.TransientThisFrame = 0u;
        m_Stats.SamplerSlotsLive = 0u;
    }

    auto DescriptorHeap::IsEnabled() const -> bool
    {
        const std::lock_guard lock(m_Mutex);
        return m_Enabled;
    }

    auto DescriptorHeap::GetBackend() const -> IDescriptorHeapBackend*
    {
        const std::lock_guard lock(m_Mutex);
        return m_Backend;
    }

    auto DescriptorHeap::GetDesc() const -> HeapDesc
    {
        const std::lock_guard lock(m_Mutex);
        return m_Desc;
    }

    auto DescriptorHeap::AnyBindlessProgramsExist() -> bool
    {
        // Lives on Shader because that is where the variant is recorded; proxied
        // here so a caller reasoning about the heap does not need to know that.
        return Shader::AnyBindlessProgramsExist();
    }

    void DescriptorHeap::SetEnabled(bool enabled)
    {
        const std::lock_guard lock(m_Mutex);
        if (!m_Initialized || m_Backend == nullptr || !m_Backend->IsBindlessSupported())
        {
            // Silently staying disabled would make "I set it and nothing
            // happened" a mystery on exactly the machines where it matters.
            if (enabled)
            {
                OLO_CORE_WARN("[RHI] Bindless requested but unavailable (initialised={}, supported={}). "
                              "Staying on the slot-based path.",
                              m_Initialized, m_Backend != nullptr && m_Backend->IsBindlessSupported());
            }
            m_Enabled = false;
            return;
        }

        // Turning the heap OFF while bindless-variant programs are already linked
        // leaves the two halves of the seam disagreeing: `HeapPathIsLive()` goes
        // false so every bind takes the slot path, while those programs keep
        // sampling `g_OloHeapOffsets` — a table nobody publishes any more. The
        // programs are cached by shader, not by heap state, so this does not heal
        // on its own.
        //
        // A warning rather than a refusal: a test fixture legitimately does this
        // while standing its own heap up, and failing the call would be worse than
        // reporting it.
        // WARNED ONCE. A test harness legitimately toggles this per fixture, so a
        // per-call warning would be a flood that trains the reader to ignore it —
        // the failure mode the asset-degradation rules already call out.
        static bool s_WarnedOnDisableWithBindlessPrograms = false;
        if (m_Enabled && !enabled && !s_WarnedOnDisableWithBindlessPrograms && AnyBindlessProgramsExist())
        {
            s_WarnedOnDisableWithBindlessPrograms = true;
            OLO_CORE_WARN("[RHI] Descriptor heap disabled while bindless-variant programs are still "
                          "linked. Those programs read the offset table, which is no longer published — "
                          "expect wrong or missing textures until they are rebuilt. (warned once)");
        }

        m_Enabled = enabled;
    }

    auto DescriptorHeap::IsPoisonOnFree() const -> bool
    {
        const std::lock_guard lock(m_Mutex);
        return m_Desc.PoisonOnFree;
    }

    auto DescriptorHeap::GetInitEpoch() const -> u64
    {
        const std::lock_guard lock(m_Mutex);
        return m_InitEpoch;
    }

    // -------------------------------------------------------------------------
    // Views
    // -------------------------------------------------------------------------

    auto DescriptorHeap::CreateView(ResourceHandle resource, const ViewDesc& view, const SamplerDesc& sampler,
                                    HeapSlotLifetime lifetime, NullSamplerKind kind) -> ViewHandle
    {
        const std::lock_guard lock(m_Mutex);
        return CreateViewLocked(resource, view, sampler, lifetime, kind);
    }

    auto DescriptorHeap::CreateViewLocked(ResourceHandle resource, const ViewDesc& view, const SamplerDesc& sampler,
                                          HeapSlotLifetime lifetime, NullSamplerKind kind) -> ViewHandle
    {
        if (!m_Enabled)
        {
            return {};
        }

        // A view of a dead resource is not an error worth asserting on — a pass
        // can legitimately ask for one during teardown — but it must not produce
        // a live offset, because the descriptor behind it would name nothing.
        if (!ResourceRegistry::Get().IsLive(resource))
        {
            ++m_Stats.DescriptorFailures;
            return {};
        }

        u32 index = 0u;
        if (lifetime == HeapSlotLifetime::Persistent)
        {
            if (m_PersistentFreeList.IsEmpty())
            {
                ++m_Stats.PersistentOverflows;
                OLO_CORE_WARN("[RHI] Descriptor heap persistent region exhausted ({} slots). "
                              "Caller falls back to the slot-based path.",
                              m_PersistentCapacity);
                return {};
            }
            index = m_PersistentFreeList.Last();
            m_PersistentFreeList.Pop(EAllowShrinking::No);
        }
        else
        {
            if (m_TransientCursor >= m_TransientCapacity)
            {
                // The ring is a per-FRAME budget, so an overflow means this
                // frame asked for more transient views than the heap was sized
                // for — recoverable (the caller binds the old way) but worth
                // seeing, because the alternative design (grow the ring) would
                // silently reintroduce mid-frame offset rewriting.
                ++m_Stats.TransientOverflows;
                // Counted as the frame's view limit only under the renderer's
                // bracket. A backend holds for every frame it records, so its
                // hold alone says nothing about how many views shared the ring.
                if ((m_FrameResetHolders & std::to_underlying(FrameResetHolder::RendererFrame)) != 0u &&
                    m_TransientFrames > 1u)
                {
                    // Not the ordinary sizing overflow: this frame's graphs
                    // share the sub-ring (HoldFrameTransientReset), so it is
                    // the number of views a frame can carry that ran out.
                    ++m_Stats.TransientOverflowsHeld;
                    if (!m_HeldOverflowReported)
                    {
                        m_HeldOverflowReported = true;
                        OLO_CORE_ERROR("[RHI] Descriptor heap transient ring exhausted ({} slots) while one frame's "
                                       "render graphs share it: the frame renders more scene views than the ring "
                                       "holds transient views for. The views past the limit bind the slot-based "
                                       "way. Reported once per heap session; Stats::TransientOverflowsHeld counts.",
                                       m_TransientCapacity);
                    }
                }
                return {};
            }
            index = m_PersistentCapacity + m_TransientFrame * m_TransientCapacity + m_TransientCursor;
            ++m_TransientCursor;
            m_Stats.TransientThisFrame = m_TransientCursor;
            m_Stats.TransientHighWater = std::max(m_Stats.TransientHighWater, m_TransientCursor);
        }

        const u64 descriptor = m_Backend->AcquireDescriptor(resource, view, sampler);
        if (descriptor == 0u)
        {
            // The backend could not realise this view. Hand the slot back rather
            // than publishing a poisoned descriptor under a live view handle —
            // a live handle whose offset reads as black is much harder to
            // diagnose than no handle at all.
            ++m_Stats.DescriptorFailures;
            if (lifetime == HeapSlotLifetime::Persistent)
            {
                m_PersistentFreeList.Add(index);
            }
            else
            {
                // Rewind the ring cursor. Safe because the lock is still held, so
                // nothing else can have taken the slot — and necessary because a
                // run of failures would otherwise exhaust the frame's transient
                // budget and start reporting overflows for a reason unrelated to
                // the frame's actual resource count.
                --m_TransientCursor;
                m_Stats.TransientThisFrame = m_TransientCursor;
            }
            return {};
        }

        ViewSlot& slot = m_Slots[index];

        // Any change invalidates every outstanding handle for this slot; +1 is
        // the cheapest change. Generation 0 is reserved for "never handed out"
        // (`Handle::IsValid` rejects it), so a wrap skips it.
        u32 generation = slot.Generation + 1u;
        if (generation == 0u)
        {
            generation = 1u;
        }

        slot.Generation = generation;
        slot.Live = true;
        slot.Lifetime = lifetime;
        slot.Resource = resource;
        slot.View = view;
        // A storage view consumes NO sampler slot. Not a saving — a correctness
        // point: the sampler heap is a separate, capacity-limited heap (§1.2a),
        // and charging image bindings to it would exhaust it with entries that
        // describe nothing, on a backend where the overflow is only a warning and
        // on Vulkan where it is a hard failure.
        slot.SamplerSlot =
            view.Usage == ViewUsage::Storage ? HeapOffset::Invalid : AcquireSamplerSlotLocked(sampler);
        slot.Descriptor = descriptor;
        slot.NullKind = kind;

        m_Mirror[index] = descriptor;
        MarkDirtyLocked(index);

        m_ViewsByResource[resource.Index].Add(index);

        ++m_Stats.ViewsCreated;
        if (lifetime == HeapSlotLifetime::Persistent)
        {
            ++m_Stats.PersistentLive;
        }

        return ViewHandle{ index, generation };
    }

    auto DescriptorHeap::GetOrCreateView(ResourceHandle resource, const ViewDesc& view, const SamplerDesc& sampler,
                                         HeapSlotLifetime lifetime, NullSamplerKind kind) -> ViewHandle
    {
        const std::lock_guard lock(m_Mutex);

        if (!m_Enabled)
        {
            return {};
        }

        if (lifetime == HeapSlotLifetime::FrameTransient)
        {
            // Never memoised — see the header. Two acquisitions of one physical
            // object within a frame MUST get two offsets, because that is how an
            // alias becomes visible in the heap instead of needing a mid-frame
            // rewrite.
            return CreateViewLocked(resource, view, sampler, lifetime, kind);
        }

        // ONE lock across lookup, mint and insert. Splitting it let two callers
        // both miss the cache and both mint a view for the same triple, leaking
        // a persistent slot per race and handing the two callers different
        // offsets for what is meant to be one memoised view.
        //
        // The sampler slot is resolved first so the cache key can carry it: two
        // views that differ only in sampler state are different views, and the
        // dedup makes that comparison an integer rather than a struct compare.
        const u32 samplerSlot = AcquireSamplerSlotLocked(sampler);
        // Acquired only to read its index; the view below takes its own
        // reference, so release this one or the refcount leaks by one per lookup
        // and the slot can never be reused.
        ReleaseSamplerSlotLocked(samplerSlot);

        const PersistentViewKey key{ .Resource = HashKey(resource), .SamplerSlot = samplerSlot, .View = view };

        if (const auto it = m_PersistentViewCache.find(key); it != m_PersistentViewCache.end())
        {
            // Revalidate rather than trust. The entry survives the resource being
            // destroyed (nothing tells the cache), so a stale hit must fall
            // through to a fresh mint instead of handing back a view whose slot
            // now belongs to someone else.
            //
            // Deliberately the NON-COUNTING check: an eviction here is the cache
            // tidying up after itself, not a caller presenting a dead handle, and
            // charging it to StaleOffsetRejections would drown the signal that
            // counter exists to carry.
            if (IsSlotLiveLocked(it->second))
            {
                return it->second;
            }
            m_PersistentViewCache.erase(it);
        }

        const ViewHandle created = CreateViewLocked(resource, view, sampler, lifetime, kind);
        if (created.IsValid())
        {
            m_PersistentViewCache[key] = created;
        }
        return created;
    }

    auto DescriptorHeap::CreateStorageView(ResourceHandle resource, const ViewDesc& view,
                                           HeapSlotLifetime lifetime) -> ViewHandle
    {
        const std::lock_guard lock(m_Mutex);

        // Forced rather than asserted. A caller that built the desc with
        // MakeStorageViewDesc already has it; a caller that hand-rolled one and
        // forgot would otherwise get a SAMPLER descriptor back from a function
        // named CreateStorageView, which is a silent wrong-kind bug rather than a
        // loud one.
        ViewDesc storage = view;
        storage.Usage = ViewUsage::Storage;
        return CreateViewLocked(resource, storage, SamplerDesc{}, lifetime, NullSamplerKind::Texture2D);
    }

    auto DescriptorHeap::GetOrCreateStorageView(ResourceHandle resource, const ViewDesc& view,
                                                HeapSlotLifetime lifetime) -> ViewHandle
    {
        ViewDesc storage = view;
        storage.Usage = ViewUsage::Storage;
        return GetOrCreateView(resource, storage, SamplerDesc{}, lifetime);
    }

    auto DescriptorHeap::UsageOf(ViewHandle view) const -> ViewUsage
    {
        const std::lock_guard lock(m_Mutex);

        const ViewSlot* slot = ValidateLocked(view);
        return slot != nullptr ? slot->View.Usage : ViewUsage::Sampled;
    }

    void DescriptorHeap::DestroyView(ViewHandle view)
    {
        const std::lock_guard lock(m_Mutex);

        const ViewSlot* slot = ValidateLocked(view);
        if (slot == nullptr)
        {
            return;
        }

        if (slot->Lifetime == HeapSlotLifetime::FrameTransient)
        {
            // Destroying a transient by hand would return its ring index to
            // nobody (the ring is a cursor, not a freelist) and would retire a
            // generation the frame boundary is about to retire anyway. Counted
            // as a stale rejection so the mistake is visible in the stats rather
            // than being a silent no-op.
            ++m_Stats.StaleOffsetRejections;
            return;
        }

        ReleaseSlotLocked(view.Index, /*publishPoison=*/true);
        m_PersistentFreeList.Add(view.Index);
        --m_Stats.PersistentLive;
    }

    auto DescriptorHeap::OffsetOf(ViewHandle view) const -> HeapOffset
    {
        const std::lock_guard lock(m_Mutex);

        const ViewSlot* slot = ValidateLocked(view);
        if (slot == nullptr)
        {
            return {};
        }

        // View index IS the resource-heap slot index — see the header. The
        // lookup exists for the generation compare, not for an indirection.
        return HeapOffset{ view.Index };
    }

    auto DescriptorHeap::SamplerOffsetOf(ViewHandle view) const -> HeapOffset
    {
        const std::lock_guard lock(m_Mutex);

        const ViewSlot* slot = ValidateLocked(view);
        if (slot == nullptr)
        {
            return {};
        }

        return HeapOffset{ slot->SamplerSlot };
    }

    auto DescriptorHeap::IsLive(ViewHandle view) const -> bool
    {
        const std::lock_guard lock(m_Mutex);
        return ValidateLocked(view) != nullptr;
    }

    auto DescriptorHeap::LifetimeOf(ViewHandle view) const -> HeapSlotLifetime
    {
        const std::lock_guard lock(m_Mutex);

        const ViewSlot* slot = ValidateLocked(view);
        // Persistent is the safe answer for an unknown view: it is the class
        // whose offsets a caller is allowed to cache, so reporting it for a dead
        // handle would be the dangerous direction — but a dead handle's offset
        // is already invalid, so nothing can act on this without first failing
        // OffsetOf.
        return slot != nullptr ? slot->Lifetime : HeapSlotLifetime::Persistent;
    }

    // -------------------------------------------------------------------------
    // Frame boundary and publication
    // -------------------------------------------------------------------------

    void DescriptorHeap::HoldFrameTransientReset(const bool hold, const FrameResetHolder holder)
    {
        bool performPending = false;
        {
            const std::lock_guard lock(m_Mutex);
            const u8 bit = std::to_underlying(holder);
            const u8 holders = hold ? static_cast<u8>(m_FrameResetHolders | bit)
                                    : static_cast<u8>(m_FrameResetHolders & ~bit);
            if (holders == m_FrameResetHolders)
            {
                return;
            }
            m_FrameResetHolders = holders;
            // The reset asked for under a hold is performed when the LAST
            // holder lets go: the renderer's frame closing inside a backend
            // frame leaves it pending for the backend to perform.
            performPending = holders == 0u && m_FrameResetPending;
            if (performPending)
            {
                m_FrameResetPending = false;
            }
        }
        if (performPending)
        {
            ResetFrameTransients();
        }
    }

    void DescriptorHeap::ResetFrameTransients()
    {
        const std::lock_guard lock(m_Mutex);
        // Render graphs can advance frames after a renderer session shuts down
        // its heap. Shutdown retains the configured capacities but clears slots.
        if (!m_Initialized)
        {
            return;
        }
        // A hold defers the reset only where there is a ring to advance. With
        // one sub-ring nothing runs behind the CPU, and deferring would make
        // every graph of the frame share one ring's slots for no reason.
        if (m_FrameResetHolders != 0u && m_TransientFrames > 1u)
        {
            m_FrameResetPending = true;
            return;
        }

        // 1. Every view this frame minted goes stale NOW — generation advance,
        //    bookkeeping release — so a transient offset held into the next
        //    frame is detectably dead (ADR 0011 §1.2). The PUBLISHED table is a
        //    different matter: the frame that indexed these slots may still be
        //    executing (the backend allows FrameTransientRingFrames in flight),
        //    and a descriptor rewritten under a running dispatch — the poison
        //    included — is a device fault on a queue that runs behind the CPU
        //    (issue #1198). With one sub-ring the write goes out as before.
        const bool singleRing = m_TransientFrames == 1u;
        const u32 usedBase = m_PersistentCapacity + m_TransientFrame * m_TransientCapacity;
        for (u32 offset = 0u; offset < m_TransientCursor; ++offset)
        {
            const u32 index = usedBase + offset;
            if (m_Slots[index].Live)
            {
                ReleaseSlotLocked(index, /*publishPoison=*/singleRing);
            }
        }

        // 2. Next frame allocates from the sub-ring last used
        //    FrameTransientRingFrames resets ago. RenderGraph::Execute runs after
        //    the backend's frame wait, which is what proves that frame retired.
        m_TransientFrame = (m_TransientFrame + 1u) % m_TransientFrames;
        m_TransientCursor = 0u;
        m_Stats.TransientThisFrame = 0u;

        // 3. Publish the poison deferred at step 1 a lap ago, now that nothing
        //    can still index these slots and before anything new lands in them.
        if (singleRing)
        {
            return;
        }
        const u32 nextBase = m_PersistentCapacity + m_TransientFrame * m_TransientCapacity;
        for (u32 offset = 0u; offset < m_TransientCapacity; ++offset)
        {
            const u32 index = nextBase + offset;
            ViewSlot& slot = m_Slots[index];
            if (!slot.PoisonPending)
            {
                continue;
            }
            slot.PoisonPending = false;
            m_Mirror[index] = slot.Descriptor; // the typed poison chosen at release
            MarkDirtyLocked(index);
            ++m_Stats.SlotsPoisoned;
        }
    }

    void DescriptorHeap::Flush()
    {
        const std::lock_guard lock(m_Mutex);

        if (!m_Enabled || m_Backend == nullptr)
        {
            return;
        }

        if (m_DirtyLast > m_DirtyFirst)
        {
            m_Backend->UploadSlots(m_DirtyFirst, m_Mirror.GetData() + m_DirtyFirst, m_DirtyLast - m_DirtyFirst);
            m_DirtyFirst = 0u;
            m_DirtyLast = 0u;
        }

        // Unconditional, even on a clean frame. A pass that unbinds the heap's
        // binding point for its own buffer would otherwise leave the next
        // frame's shaders indexing whatever is there — and unlike a missing
        // texture bind, that reads as a plausible frame rather than an obvious
        // one, because the offsets are still perfectly valid indices.
        m_Backend->BindHeap();
    }

    void DescriptorHeap::RetireResource(ResourceHandle resource)
    {
        const std::lock_guard lock(m_Mutex);

        // NOT gated on m_Enabled, unlike InvalidateResource. Views minted while
        // the heap was on must still be torn down if the toggle flips off before
        // the texture dies — otherwise their residency outlives the object and
        // the delete faults anyway.
        if (m_Backend == nullptr)
        {
            return;
        }

        const auto it = m_ViewsByResource.find(resource.Index);
        if (it == m_ViewsByResource.end())
        {
            return;
        }

        // ReleaseSlotLocked erases from m_ViewsByResource as it goes, so iterate
        // a copy rather than the live vector.
        const TArray<u32> indices = it->second;
        for (const u32 index : indices)
        {
            ViewSlot& slot = m_Slots[index];
            if (!slot.Live || slot.Resource != resource)
            {
                continue;
            }

            const bool persistent = slot.Lifetime == HeapSlotLifetime::Persistent;

            // Drops residency (refcounted), poisons the published slot and
            // advances the generation so held handles report stale.
            //
            // A TRANSIENT slot reaches this loop too (see the free-list note
            // below), and retiring a resource mid-frame is exactly when its
            // sub-ring may still be in flight. Publishing poison here would put
            // the previous frame's GPU work back onto a rewritten descriptor —
            // the hazard the sub-rings exist to remove — so defer it to
            // ResetFrameTransients, which publishes one lap later. With a single
            // ring there is nothing to defer to, so poison immediately as before.
            ReleaseSlotLocked(index, /*publishPoison=*/persistent || m_TransientFrames == 1u);

            // A transient slot belongs to the ring cursor and is reclaimed
            // wholesale at the frame boundary; handing it to the free list would
            // let it be allocated twice in one frame.
            if (persistent)
            {
                m_PersistentFreeList.Add(index);
                if (m_Stats.PersistentLive > 0u)
                {
                    --m_Stats.PersistentLive;
                }
            }
        }

        // Any memoised entry now points at a retired view. GetOrCreateView
        // revalidates before returning a hit, so a stale entry is already safe —
        // but dropping them here keeps the cache from growing across a resize
        // storm, and makes the next lookup a clean miss rather than a
        // validate-then-evict.
        std::erase_if(m_PersistentViewCache,
                      [this](const auto& entry)
                      { return !IsSlotLiveLocked(entry.second); });
    }

    void DescriptorHeap::InvalidateResource(ResourceHandle resource)
    {
        const std::lock_guard lock(m_Mutex);

        if (!m_Enabled || m_Backend == nullptr)
        {
            return;
        }

        const auto it = m_ViewsByResource.find(resource.Index);
        if (it == m_ViewsByResource.end())
        {
            return;
        }

        for (const u32 index : it->second)
        {
            ViewSlot& slot = m_Slots[index];
            if (!slot.Live || slot.Resource != resource)
            {
                continue;
            }

            // Drop the stale descriptor BEFORE acquiring the replacement. The
            // opposite order looks safer and is not: `ARB_bindless_texture`
            // refuses to make an already-resident handle resident again, and the
            // recreated storage can be handed the same driver name — so
            // acquire-then-release can hand back a descriptor for the object it
            // is about to drop residency for.
            m_Backend->ReleaseDescriptor(slot.Descriptor, slot.View.Usage);

            const SamplerDesc sampler = slot.SamplerSlot < static_cast<u32>(m_SamplerSlots.Num())
                                            ? m_SamplerSlots[slot.SamplerSlot].Desc
                                            : SamplerDesc{};
            u64 descriptor = m_Backend->AcquireDescriptor(slot.Resource, slot.View, sampler);
            if (descriptor == 0u)
            {
                // Deliberately NOT the same policy as CreateView, which hands
                // the slot back rather than publishing poison under a live view.
                // Here the view already exists and callers may legitimately hold
                // its offset (persistent offsets are cacheable — ADR 0011 §1.2),
                // so retiring it would invalidate a handle that did nothing
                // wrong. Poisoning renders black, which is the honest answer to
                // "the resource behind this view could not be re-described".
                //
                // PUBLISH THE POISON DESCRIPTOR, NOT THE ZERO. The comment above
                // has always said "poisoning renders black"; the code used to
                // store the returned 0 verbatim, and a zero bindless handle is
                // not black — sampling one is UNDEFINED BEHAVIOUR, which is the
                // exact reason `NullDescriptor` exists as a real resident texture
                // rather than a constant. So the failure path was resting on the
                // driver luck the rest of this class is built to avoid, and it is
                // reached precisely when something has already gone wrong (the
                // resource died under a live view) — the worst moment for the
                // instrument to become non-deterministic.
                ++m_Stats.DescriptorFailures;
                descriptor = PoisonDescriptorLocked(slot.View.Usage, slot.NullKind, slot.View.FormatOverride);
            }

            slot.Descriptor = descriptor;
            m_Mirror[index] = descriptor;
            MarkDirtyLocked(index);
        }
    }

    // -------------------------------------------------------------------------
    // Internals
    // -------------------------------------------------------------------------

    auto DescriptorHeap::IsSlotLiveLocked(ViewHandle view) const -> bool
    {
        if (!view.IsValid() || view.Index >= static_cast<u32>(m_Slots.Num()))
        {
            return false;
        }
        const ViewSlot& slot = m_Slots[view.Index];
        return slot.Live && slot.Generation == view.Generation;
    }

    auto DescriptorHeap::ValidateLocked(ViewHandle view) const -> const ViewSlot*
    {
        if (!view.IsValid() || view.Index >= static_cast<u32>(m_Slots.Num()))
        {
            ++m_Stats.StaleOffsetRejections;
            return nullptr;
        }

        const ViewSlot& slot = m_Slots[view.Index];
        if (!slot.Live || slot.Generation != view.Generation)
        {
            ++m_Stats.StaleOffsetRejections;
            return nullptr;
        }

        return &slot;
    }

    void DescriptorHeap::ReleaseSlotLocked(u32 index, const bool publishPoison)
    {
        ViewSlot& slot = m_Slots[index];
        if (!slot.Live)
        {
            return;
        }

        // Read the kind BEFORE the slot is reset — `slot.View` is cleared below,
        // and both the release call and the poison value depend on it.
        const ViewUsage usage = slot.View.Usage;

        if (m_Backend != nullptr)
        {
            m_Backend->ReleaseDescriptor(slot.Descriptor, usage);
        }

        ReleaseSamplerSlotLocked(slot.SamplerSlot);

        // Advance the generation so every outstanding ViewHandle for this slot
        // becomes permanently stale. For a frame-transient view this is what
        // ENFORCES ADR 0011 §1.2's "never stored across a use": a transient
        // offset held into the next frame does not merely go stale, it is
        // DETECTABLY stale, and OffsetOf answers invalid rather than handing
        // back an index that now belongs to someone else.
        u32 generation = slot.Generation + 1u;
        if (generation == 0u)
        {
            generation = 1u;
        }

        if (const auto it = m_ViewsByResource.find(slot.Resource.Index); it != m_ViewsByResource.end())
        {
            it->second.Remove(index);
            if (it->second.IsEmpty())
            {
                m_ViewsByResource.erase(it);
            }
        }

        // CAPTURED BEFORE THE RESET, exactly as `usage` already is. Poisoning with
        // the 2D null regardless of the view's type put a samplerCube reader that
        // still held this offset — a cached material UBO, say — back onto an
        // undefined read, which is the defect the typed nulls exist to remove
        // (issue #691).
        const NullSamplerKind releasedKind = slot.NullKind;
        // Captured for the same reason and at the same moment: slot.View is about
        // to be reset, and a storage view's format is the only thing that says
        // which null image its readers can legally load through.
        const Format releasedFormat = slot.View.FormatOverride;

        slot.Generation = generation;
        slot.Live = false;
        slot.Resource = {};
        slot.View = {};
        slot.SamplerSlot = HeapOffset::Invalid;
        slot.NullKind = NullSamplerKind::Texture2D;
        slot.Descriptor = PoisonDescriptorLocked(usage, releasedKind, releasedFormat);

        if (m_Desc.PoisonOnFree)
        {
            if (!publishPoison)
            {
                // A frame-transient slot whose frame may still be executing: the
                // bookkeeping above already made every handle stale, but the
                // published table must not change under a running dispatch.
                // ResetFrameTransients publishes `slot.Descriptor` when this
                // sub-ring comes around again (issue #1198).
                slot.PoisonPending = true;
                return;
            }
            // Overwrite the published table too, not just the bookkeeping. The
            // whole value of poison is that a use-after-free renders
            // deterministically wrong instead of showing the previous tenant —
            // which is what LIFO slot reuse would otherwise hide in steady
            // state, exactly as the transient POOL hides it
            // (docs/agent-rules/render-graph-transient-aliasing.md).
            m_Mirror[index] = PoisonDescriptorLocked(usage, releasedKind, releasedFormat);
            MarkDirtyLocked(index);
            ++m_Stats.SlotsPoisoned;
        }
    }

    auto DescriptorHeap::AcquireSamplerSlotLocked(const SamplerDesc& sampler) -> u32
    {
        // Deduplicated by VALUE — ADR 0011 §1.2a. On OpenGL, filter and wrap
        // state lives on the texture object, so the engine has no shareable
        // sampler concept to convert; this is new machinery whose only consumer
        // today is the contract test, and it exists so the Vulkan sampler heap
        // arrives with a proven allocator rather than an invented one.
        //
        // The comparison is `SamplerDesc`'s defaulted `operator==`, which
        // includes the `f32 MaxAnisotropy` member. That is EXACT float equality,
        // and it is correct here rather than a violation of the float-comparison
        // rule: these are cache KEYS copied verbatim from a caller's literal, not
        // computed quantities, so two descs that should share a slot are
        // bit-identical and two that should not are visibly different. An epsilon
        // compare would make slot identity depend on iteration order.
        for (u32 index = 0u; index < static_cast<u32>(m_SamplerSlots.Num()); ++index)
        {
            if (m_SamplerSlots[index].Desc == sampler)
            {
                ++m_SamplerSlots[index].RefCount;
                return index;
            }
        }

        if (static_cast<u32>(m_SamplerSlots.Num()) >= m_Desc.SamplerSlotCapacity)
        {
            // Sharing slot 0 is wrong-but-bounded, and it is the only failure
            // here that does not cost correctness on THIS backend: under
            // ARB_bindless_texture the sampler state is baked into the texture
            // handle, so the sampler slot is bookkeeping. A Vulkan backend must
            // treat this as a hard error instead.
            OLO_CORE_WARN("[RHI] Sampler heap exhausted ({} slots); reusing slot 0. "
                          "Harmless on OpenGL (sampler state is baked into the texture handle), "
                          "NOT harmless on a split-heap backend.",
                          m_Desc.SamplerSlotCapacity);
            // Still take a reference. The caller releases whatever index it is
            // handed, so returning slot 0 unreferenced would under-count it and
            // eventually free a slot that views still point at.
            if (!m_SamplerSlots.IsEmpty())
            {
                ++m_SamplerSlots[0].RefCount;
            }
            return 0u;
        }

        m_SamplerSlots.Add(SamplerSlot{ .Desc = sampler, .RefCount = 1u });
        m_Stats.SamplerSlotsLive = static_cast<u32>(m_SamplerSlots.Num());
        return static_cast<u32>(m_SamplerSlots.Num()) - 1u;
    }

    void DescriptorHeap::ReleaseSamplerSlotLocked(u32 samplerSlot)
    {
        if (samplerSlot >= static_cast<u32>(m_SamplerSlots.Num()))
        {
            return;
        }

        SamplerSlot& slot = m_SamplerSlots[samplerSlot];
        if (slot.RefCount > 0u)
        {
            --slot.RefCount;
        }

        // Slots are NOT compacted when the refcount hits zero. Compacting would
        // move every later sampler slot and therefore change offsets that live
        // views already published — the exact mid-frame offset rewrite the
        // transient ring exists to avoid, reintroduced in the sampler heap.
        // A zero-refcount slot is simply reusable by the next matching desc.
    }

    void DescriptorHeap::MarkDirtyLocked(u32 index)
    {
        if (m_DirtyLast <= m_DirtyFirst)
        {
            m_DirtyFirst = index;
            m_DirtyLast = index + 1u;
            return;
        }

        // One coalesced range rather than a set of indices. The heap is written
        // in bursts (a frame's transient views are contiguous by construction,
        // and persistent views are created at load time), so the span is tight
        // in practice and the upload is one call instead of N.
        m_DirtyFirst = std::min(m_DirtyFirst, index);
        m_DirtyLast = std::max(m_DirtyLast, index + 1u);
    }

    auto DescriptorHeap::GetStats() const -> Stats
    {
        const std::lock_guard lock(m_Mutex);
        Stats stats = m_Stats;
        stats.SamplerSlotsLive = static_cast<u32>(m_SamplerSlots.Num());
        return stats;
    }

    void DescriptorHeap::ResetCounters()
    {
        const std::lock_guard lock(m_Mutex);
        m_Stats.StaleOffsetRejections = 0u;
        m_Stats.TransientOverflows = 0u;
        m_Stats.TransientOverflowsHeld = 0u;
        m_Stats.PersistentOverflows = 0u;
        m_Stats.DescriptorFailures = 0u;
        m_Stats.SlotsPoisoned = 0u;
        m_Stats.ViewsCreated = 0u;
        m_Stats.TransientHighWater = 0u;
    }

    // -------------------------------------------------------------------------
    // The free function declared in RHIResources.h.
    //
    // Declared there and left undefined — the same state `GetNativeHandleForDebug`
    // was in before the registry defined it. Defined here
    // because the heap is the only thing that can answer it.
    //
    // The spelling is `RHI::OffsetOf`, not `Heap::OffsetOf`. ADR 0011 and the
    // handover both say `Heap::OffsetOf`, but the DECLARATION
    // actually left behind is a namespace-scope free function, and implementing
    // the declared vocabulary rather than the described one is the lesson the sweep
    // step 2 paid for (`RHI::MemoryResidency` was nearly reinvented as
    // `BufferUsage`). The member `DescriptorHeap::OffsetOf` exists for callers
    // that already hold a heap reference; this is the one the ADR's call sites
    // name.
    // -------------------------------------------------------------------------
    auto OffsetOf(ViewHandle view) -> HeapOffset
    {
        return DescriptorHeap::Get().OffsetOf(view);
    }
} // namespace OloEngine::RHI
