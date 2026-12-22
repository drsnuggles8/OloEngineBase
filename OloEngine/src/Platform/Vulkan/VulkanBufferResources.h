#pragma once

#include "OloEngine/Core/Base.h"

#if OLO_WITH_VULKAN

// =============================================================================
// VulkanBufferResources.h — #691: the buffer-shaped resource factories
// (UniformBuffer / VertexBuffer / IndexBuffer / VertexArray) on Vulkan.
//
// The design center is ADR 0011 §4: per-draw data reaches shaders as ONE GPU
// pointer into the frame arena, so a Vulkan "uniform buffer" is not a bound
// object at all — it is a CPU shadow plus a lazily (re)pushed arena range
// whose device address the draw-time root-data writer embeds. Binding is
// what dies; the address is what survives.
//
//  - VulkanUniformBuffer: CPU shadow (the base class's m_LocalData) + a
//    versioned per-frame arena push. SetData mid-frame allocates a NEW range,
//    so draws recorded before the write keep the old contents — the GL
//    ordering semantics, reproduced without any hazard tracking.
//  - VulkanVertexBuffer: persistent VMA storage for static mesh and BLAS
//    inputs, plus frame-arena snapshots for mutable vertex-pull streams.
//    VulkanIndexBuffer is constructor-uploaded persistent storage, consumed
//    by vkCmdBindIndexBuffer3KHR.
//  - VulkanVertexArray: a pure CPU aggregate (buffer refs + layout). Vulkan
//    has no VAO object; the draw path resolves the aggregate through
//    VulkanRootObjectRegistry from the packet's vertexArrayID handle.
//
// This header exposes Vulkan types directly — it is included only by
// Platform/Vulkan siblings and by OLO_WITH_VULKAN-guarded engine factory TUs
// (the sanctioned factory-include pattern, rhi-abstraction-boundary.md).
//
// Thread-safety: NONE, deliberately — render thread only, like the rest of
// the backend (GPU object creation is marshalled there by the asset system).
// =============================================================================

#include "Platform/Vulkan/VulkanDevice.h"
#include "Platform/Vulkan/VulkanBufferHeap.h"

#include "OloEngine/Renderer/IndexBuffer.h"
#include "OloEngine/Renderer/RHI/RHIResourceRegistry.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Renderer/VertexArray.h"
#include "OloEngine/Renderer/VertexBuffer.h"

#include <atomic>
#include <mutex>
#include <unordered_map>
#include <vector>
#ifdef OLO_DEBUG
#include <stacktrace>
#endif

namespace OloEngine
{
    // -------------------------------------------------------------------------
    // VulkanRootObjectRegistry — handle → backend object side table.
    //
    // The dispatch path receives RHI::ResourceHandle in its packets
    // (BindUniformBuffer / BindStorageBuffer / BindVertexArrayRaw), and the
    // Vulkan draw path needs the OBJECT back (to ask for a device address or
    // an index buffer), not a native name — RHI::ResourceRegistry only
    // resolves handle → native u64, and for arena-backed UBOs and CPU-side
    // VAOs there is no native object at all. Same side-table pattern as
    // VulkanImageInfoRegistry: registered in constructors, unregistered in
    // destructors, render-thread only, process-wide and deliberately leaked.
    //
    // Lookup validates the GENERATION (the key packs index + generation), so
    // a stale handle to a destroyed object misses instead of dereferencing a
    // dangling pointer.
    // -------------------------------------------------------------------------
    enum class VulkanRootObjectKind : u8
    {
        UniformBuffer,
        StorageBuffer,
        VertexArray,
        Shader,        ///< VulkanShader — resolved by BindShaderProgram packets.
        VertexBuffer,  ///< VulkanVertexBuffer — registered for DIAGNOSTICS only (#810):
                       ///< the draw path reaches a vertex stream by device address, so
                       ///< nothing binds through this entry. It exists because the
                       ///< resource inspector's Vulkan arm needs a handle -> object hop
                       ///< to answer "how big is this buffer?", which the RHI registry
                       ///< (handle -> native only) cannot.
        IndexBuffer,   ///< VulkanIndexBuffer — same, diagnostics only.
        ComputeShader, ///< VulkanComputeShader; not layout-compatible with VulkanShader.
        Framebuffer,   ///< VulkanFramebuffer — resolved by the raw-handle framebuffer ops
                       ///< (clears / blits / draw-attachment selection, #691).
                       ///< Needed because the FB registers native = 0 (no VkFramebuffer
                       ///< exists under dynamic rendering), so ResourceRegistry cannot
                       ///< resolve it — the same "no native object" reason VAOs live here.
    };

    class VulkanRootObjectRegistry
    {
      public:
        [[nodiscard]] static VulkanRootObjectRegistry& Get();

        void Register(RHI::ResourceHandle handle, VulkanRootObjectKind kind, void* object);
        void Unregister(RHI::ResourceHandle handle);

        struct Entry
        {
            VulkanRootObjectKind Kind{};
            void* Object = nullptr;
        };
        // nullptr when the handle was never registered or is stale. The
        // pointer is invalidated by the next Register/Unregister — use, don't
        // hold.
        [[nodiscard]] const Entry* Lookup(RHI::ResourceHandle handle) const;

        // Teardown forensics (#691 — the close-button VMA abort):
        // after the full renderer/layer teardown, every VertexArray still
        // registered here is a leak suspect keeping its vertex/index buffers'
        // VMA allocations alive into vmaDestroyAllocator. Logs each survivor
        // with its Debug-captured creation call stack; no-op in non-Debug.
        void LogSurvivingVertexArrays() const;

        // Forced release of every surviving shader's VkShaderModules at
        // context teardown — the central-registry-owns-native-lifetime
        // pattern: a shader Ref lingering in a stray static becomes an inert
        // zombie instead of a vkDestroyDevice leak
        // (VUID-vkDestroyDevice-device-05137). Runs in ALL configs.
        void ReleaseSurvivingShaderModules();

      private:
        VulkanRootObjectRegistry() = default;

        [[nodiscard]] static u64 Key(RHI::ResourceHandle handle)
        {
            return (static_cast<u64>(handle.Generation) << 32) | handle.Index;
        }

        std::unordered_map<u64, Entry> m_Entries;
    };

    // -------------------------------------------------------------------------
    // VulkanRawBufferRegistry — the object-less buffer family behind the
    // CreateBufferHandle / AllocateBufferStorage / ReadBufferSubData /
    // DeleteBuffer facade entries (#691).
    //
    // GL's shape is a bare glCreateBuffers name whose storage is allocated
    // later by glNamedBufferData; production consumers are readback staging
    // rings (ShaderDebugDraw's per-channel DeviceToHost header copies) and
    // GPU-written scratch. There is no engine-side C++ object to hang the
    // VkBuffer off, so this side table owns {VkBuffer, VmaAllocation, mapping}
    // keyed by the minted handle. The handle's registry native is kept in sync
    // (0 until AllocateBufferStorage creates storage, the VkBuffer after), so
    // generic native resolution (CopyBufferSubData, barrier lowering) works on
    // raw buffers exactly as on object-backed ones.
    //
    // Render-thread only, same as everything else here.
    // -------------------------------------------------------------------------
    class VulkanRawBufferRegistry
    {
      public:
        struct Entry
        {
            VkBuffer Buffer = VK_NULL_HANDLE;
            VmaAllocation Allocation = VK_NULL_HANDLE;
            void* Mapped = nullptr; ///< Non-null for host-visible residencies.
            bool Coherent = true;
            u64 Size = 0;
            RHI::MemoryResidency Residency = RHI::MemoryResidency::DeviceLocal;
            /// Root-data address, for a raw buffer bound to an SSBO binding
            /// point (issue #1052). Object-backed buffers keep theirs on the
            /// object; a raw buffer has no object, so it lives here.
            VkDeviceAddress DeviceAddress = 0;
        };

        [[nodiscard]] static VulkanRawBufferRegistry& Get();

        // Mints the identity (registry native = 0 until storage exists).
        [[nodiscard]] RHI::ResourceHandle CreateHandle();
        // (Re)creates the VMA buffer at `sizeBytes` for `residency`
        // (DeviceToHost => HOST_VISIBLE mapped, the readback-ring case). An
        // existing buffer goes through VulkanDeferredReclaim — GL's
        // glNamedBufferData orphaning semantics.
        //
        // `requireHostCoherentMap` is AllocatePersistentUploadStorage's contract
        // (issue #1052): GL's glNamedBufferStorage(WRITE|PERSISTENT|COHERENT)
        // hands back a pointer the caller memcpys through and then reads on the
        // device with no flush call anywhere. Demanding the property up front is
        // what makes that safe — VMA's ordinary HostToDevice arm is allowed to
        // place the buffer in DEVICE_LOCAL memory and stage transfers instead,
        // which leaves Mapped null and would silently drop every write.
        void Allocate(RHI::ResourceHandle handle, u64 sizeBytes, RHI::MemoryResidency residency,
                      bool requireHostCoherentMap = false);
        // Null when the handle was never minted here (or is stale).
        [[nodiscard]] Entry* Lookup(RHI::ResourceHandle handle);
        // Deferred-reclaims the buffer, unregisters the identity, drops the
        // entry. Safe on foreign/stale handles (no-op).
        void Destroy(RHI::ResourceHandle handle);

      private:
        VulkanRawBufferRegistry() = default;

        [[nodiscard]] static u64 Key(RHI::ResourceHandle handle)
        {
            return (static_cast<u64>(handle.Generation) << 32) | handle.Index;
        }

        std::unordered_map<u64, Entry> m_Entries;
    };

    [[nodiscard]] VulkanBufferView ResolveVulkanBufferView(RHI::ResourceHandle handle);

    // -------------------------------------------------------------------------
    // VulkanUniformBuffer — arena-versioned uniform data, no VkBuffer of its
    // own.
    //
    // GetRootDataAddress() is the draw-record-time seam: it (re)pushes the
    // shadow into the current frame-arena slot when the data changed or a new
    // frame began, and returns the address the root-data writer embeds. A
    // mid-frame SetData therefore gives later draws a NEW range while earlier
    // draws keep referencing the old one — exactly GL's command-ordered
    // glNamedBufferSubData semantics, with no sync tracking, because arena
    // ranges live for the full kFramesInFlight window by contract.
    // -------------------------------------------------------------------------
    class VulkanUniformBuffer : public UniformBuffer
    {
      public:
        VulkanUniformBuffer(u32 size, u32 binding);
        ~VulkanUniformBuffer() override;

        void SetData(const UniformData& data) override;
        // The base convenience overload writes m_LocalData BEFORE it reaches
        // SetData(UniformData), so the rule-6 writer claim has to happen here,
        // ahead of that shadow write (#806).
        void SetData(const void* data, u32 size, u32 offset = 0) override;

        // No driver bind — the address travels in root data. What Bind()
        // MEANS here is GL's glBindBufferBase semantics: publish this buffer
        // as its binding point's occupant in VulkanBindingState so the
        // draw-time root writer can find it.
        void Bind() const override;

        // The mirror of Bind: clears this buffer from its binding point's
        // occupancy record so the draw-time root writer stops finding it.
        void Unbind() const override;

        // Diagnostics-only field: a native GL name does not exist here.
        [[nodiscard]] u32 GetRendererID() const override
        {
            return 0;
        }

        [[nodiscard]] RHI::ResourceHandle GetRHIHandle() const override
        {
            return m_RHIHandle.Get();
        }

        [[nodiscard]] u32 GetBinding() const
        {
            return m_Binding;
        }
        [[nodiscard]] u32 GetAllocatedSize() const
        {
            return m_AllocatedSize;
        }
        // The byte range a shader that reads this buffer is handed: the
        // constructor's size, or the shadow's when SetData grew it past that
        // (EnsureShadow), since GetRootDataAddress pushes the whole shadow.
        // This is what the block contract judges; the allocated size alone
        // would refuse a block every byte of which is present.
        [[nodiscard]] u32 GetReadableSize() const
        {
            return std::max(m_AllocatedSize, m_Size);
        }

        // Draw-record-time address of this buffer's current contents in the
        // frame arena. Zero if this buffer has no data.
        [[nodiscard]] VkDeviceAddress GetRootDataAddress();
        void PrepareForParallelRead() override
        {
            (void)GetRootDataAddress();
        }

      private:
        // Grows the base-class shadow to at least `requiredSize`, zero-filling
        // new bytes (the base convenience SetData grows it too; direct
        // SetData(UniformData) callers bypass that, so we own growth here).
        void EnsureShadow(u32 requiredSize);

        u32 m_AllocatedSize = 0;
        u32 m_Binding = 0;

        u64 m_DataVersion = 1;
        std::atomic<u64> m_ParallelWriter{ 0 }; ///< (region << 32 | item) of the region's first RecordParallel writer (ClaimParallelWriter).
        u64 m_PushedVersion = 0;
        u64 m_PushedFrameGeneration = ~0ull;
        VkDeviceAddress m_CurrentAddress = 0;

        // Identity with native = 0: there is no persistent VkBuffer to name —
        // the arena slot buffer is shared and its ranges are transient.
        RHI::ScopedResourceHandle m_RHIHandle;
    };

    // -------------------------------------------------------------------------
    // VulkanVertexBuffer — persistent heap slice, pulled by device address.
    //
    // Usage includes STORAGE_BUFFER because §5's vertex pulling reads the
    // stream through `layout(std430, binding = 57) readonly buffer` — the
    // pipeline maps that block to this buffer's address via the root struct.
    // -------------------------------------------------------------------------
    class VulkanVertexBuffer : public VertexBuffer
    {
      public:
        explicit VulkanVertexBuffer(u32 size);
        VulkanVertexBuffer(const void* data, u32 size);
        ~VulkanVertexBuffer() override;

        // No-ops: geometry reaches the shader via device address, and the
        // VAO-shaped bind state lives in the draw path's binding tracker.
        void Bind() const override
        {
        }
        void Unbind() const override
        {
        }

        void SetData(const VertexData& data) override;

        // Writes [offset, offset + bytes) of a buffer no command has read yet
        // (#1608): a memcpy into its mapping, ordered before every use by
        // construction. False when it is not host-mapped or the range does not
        // fit; the caller then stages the write.
        [[nodiscard]] bool WriteBeforeFirstUse(u64 offset, const void* data, u64 bytes);

        [[nodiscard]] const BufferLayout& GetLayout() const override
        {
            return m_Layout;
        }
        void SetLayout(const BufferLayout& layout) override
        {
            m_Layout = layout;
        }

        // Diagnostics-only field: a native GL name does not exist here.
        [[nodiscard]] u32 GetBufferHandle() const override
        {
            return 0;
        }

        [[nodiscard]] VulkanBufferView GetBufferView() const
        {
            return m_Slice.View;
        }
        [[nodiscard]] VkBuffer GetVkBuffer() const
        {
            return m_Slice.View.Buffer;
        }
        [[nodiscard]] VkDeviceSize GetBufferOffset() const
        {
            return m_Slice.View.Offset;
        }
        [[nodiscard]] u64 GetDeviceAddress() const override
        {
            // A BLAS build or deformation dispatch can still be reading this
            // allocation when the next frame rewrites the mesh. Raster's
            // GetPullAddress snapshots do not protect these readers.
            if (!m_PersistentAddressExposed.load(std::memory_order_relaxed))
                m_PersistentAddressExposed.store(true, std::memory_order_relaxed);
            return m_OrderedWriteFailed.load(std::memory_order_relaxed) ? 0u : m_Slice.View.Address;
        }

        // Binding a foliage SSBO does not make it a ray input. Keep its
        // existing upload policy and full allocation for indexed reads.
        [[nodiscard]] u64 GetStorageAddress() const
        {
            return m_Slice.View.Address;
        }
        [[nodiscard]] u32 GetSize() const
        {
            return m_Size;
        }
        [[nodiscard]] RHI::ResourceHandle GetRHIHandle() const override
        {
            return m_RHIHandle.Get();
        }

        // Draw-record-time address of this stream's CURRENT contents, and the
        // address the §5 pull path must use.
        //
        // Upload-once streams (every mesh) never take a snapshot: they return
        // the persistent allocation, unchanged, so static geometry costs no
        // arena traffic and stays valid as a ray-tracing build input.
        //
        // Every write after construction makes the stream mutable. Its draws
        // use frame-arena snapshots starting with the first rewrite, including
        // a stream updated only once per frame. Static mesh uploads remain on
        // the persistent allocation.
        //
        // EXCEPT a stream whose writes outgrow the arena (#1446) or whose
        // persistent address was exposed on a ray-query device: see
        // IsCommandOrdered. Its draws read the persistent allocation, which
        // its writes reach as copies recorded in command order.
        //
        // Safe to call from several RecordParallel items at once. Unlike
        // VulkanUniformBuffer, whose address the fork primes before the region,
        // nothing primes a streamed vertex stream — the draw path reaches it
        // through the VAO, which the fork does not walk. So the memo is taken
        // under a lock rather than assumed single-threaded; contention is one
        // push per stream per frame.
        [[nodiscard]] VkDeviceAddress GetPullAddress() const;

        // Whether this stream's writes are recorded transfers into the
        // persistent allocation rather than frame-arena snapshots (#1446).
        //
        // A snapshot is the whole written range pushed into a 16 MiB arena slot
        // shared by every root-data allocation in the frame. A bound groom
        // rewrites 125-219 MB every frame, so its snapshot could never fit and
        // every one of its draws was dropped. Such a stream is written the way
        // UploadBufferSubData writes: a staged vkCmdCopyBuffer in the frame's
        // command buffer, between barriers. That keeps the two guarantees the
        // snapshot exists for — a draw recorded between two writes sees the
        // first (command order), and a write cannot race the previous frame's
        // reads (queue order) — without any arena space. Sticky once set.
        [[nodiscard]] bool IsCommandOrdered() const
        {
            return m_CommandOrdered;
        }

        // The written size above which a stream leaves the arena: half a slot.
        // Below it the snapshot is cheaper (no transfer, no rendering-scope
        // break per write) and every stream that worked before #1446 —
        // particle batches, the 3.8 MB and 5.8 MB precipitation streams — stays
        // exactly where it was.
        [[nodiscard]] static u64 CommandOrderedThresholdBytes();

      private:
        void CreateBuffer(const void* initialData);
        void ReleaseBuffer();
        [[nodiscard]] bool WriteCommandOrdered(const VertexData& data);

        BufferLayout m_Layout;
        u32 m_Size = 0;

        VulkanBufferSlice m_Slice;
        RHI::ScopedResourceHandle m_RHIHandle;

        // Streaming state. Static constructor uploads never allocate a shadow.
        std::vector<u8> m_Shadow;
        u32 m_ShadowSize = 0;
        bool m_Streamed = false;
        bool m_InitialUploadDone = false; ///< CreateBuffer's own upload is not a rewrite.
        bool m_HadInitialData = false;
        bool m_CommandOrdered = false; ///< See IsCommandOrdered (#1446).
        ///< The last command-ordered write was refused (staging, worker, submit).
        ///< The persistent bytes are then stale at a VALID address, which no
        ///< draw-time check can see, so GetPullAddress returns 0 and root assembly
        ///< drops the draw until a write lands. Atomic: read by recording workers.
        std::atomic<bool> m_OrderedWriteFailed{ false };
        mutable std::atomic<bool> m_PersistentAddressExposed{ false };
        mutable std::atomic<u64> m_PersistentDrawGeneration{ 0 };
        ///< (region << 32 | item) of the region's first RecordParallel writer — a streamed
        ///< stream is a written object like any other, and rule 6 applies to it.
        std::atomic<u64> m_ParallelWriter{ 0 };
        u64 m_DataVersion = 0;
        // Memoization of the per-frame push, hence mutable: GetPullAddress()
        // is logically a read of "where are my current bytes", and the draw
        // path holds the VAO (and so the stream) by const pointer. Guarded
        // because worker items can reach it concurrently (see GetPullAddress).
        mutable std::mutex m_PullMemoMutex;
        mutable u64 m_PushedVersion = ~u64{ 0 };
        mutable u64 m_PushedFrameGeneration = ~u64{ 0 };
        mutable VkDeviceAddress m_CurrentAddress = 0;
    };

    // -------------------------------------------------------------------------
    // VulkanIndexBuffer — persistent heap slice for vkCmdBindIndexBuffer3KHR.
    // The engine's index format is fixed 32-bit (IndexBuffer.h contract).
    // -------------------------------------------------------------------------
    class VulkanIndexBuffer : public IndexBuffer
    {
      public:
        VulkanIndexBuffer(const u32* indices, u32 count);
        ~VulkanIndexBuffer() override;

        void Bind() const override
        {
        }
        void Unbind() const override
        {
        }

        [[nodiscard]] u32 GetCount() const override
        {
            return m_Count;
        }
        // Diagnostics-only field: a native GL name does not exist here.
        [[nodiscard]] u32 GetBufferHandle() const override
        {
            return 0;
        }

        [[nodiscard]] VulkanBufferView GetBufferView() const
        {
            return m_Slice.View;
        }
        [[nodiscard]] VkBuffer GetVkBuffer() const
        {
            return m_Slice.View.Buffer;
        }
        [[nodiscard]] VkDeviceSize GetBufferOffset() const
        {
            return m_Slice.View.Offset;
        }
        [[nodiscard]] RHI::ResourceHandle GetRHIHandle() const override
        {
            return m_RHIHandle.Get();
        }
        [[nodiscard]] u64 GetDeviceAddress() const override
        {
            return m_Slice.View.Address;
        }

      private:
        void ReleaseBuffer();

        u32 m_Count = 0;
        VulkanBufferSlice m_Slice;
        RHI::ScopedResourceHandle m_RHIHandle;
    };

    // -------------------------------------------------------------------------
    // VulkanVertexArray — CPU-side aggregate; no GPU object exists.
    //
    // The draw path resolves the packet's vertexArrayID through
    // VulkanRootObjectRegistry to this object, then takes the FIRST vertex
    // buffer's device address as the §5 pull stream and the index buffer for
    // vkCmdBindIndexBuffer3KHR. Multi-stream pulling (a second vertex buffer
    // holding per-instance attributes) is NOT modelled — instancing data
    // travels the InstanceData SSBO (glsl-shaders.md §6a), and a pass that
    // genuinely needs a second attribute stream surfaces as a loud draw-time
    // error rather than reading garbage.
    // -------------------------------------------------------------------------
    class VulkanVertexArray : public VertexArray
    {
      public:
        VulkanVertexArray();
        ~VulkanVertexArray() override;

        void Bind() const override
        {
        }
        void Unbind() const override
        {
        }

        void AddVertexBuffer(const Ref<VertexBuffer>& vertexBuffer) override;
        void AddInstanceBuffer(const Ref<VertexBuffer>& vertexBuffer) override;
        // Deliberate no-op, and deliberately NOT recorded in m_VertexBuffers:
        // the constant-attribute stub exists only to keep GL attribute-layout
        // permutations uniform (see VertexArray::AddConstantVertexBuffer).
        // The Vulkan pull path stubs optional streams in-shader, and recording
        // the 8-byte buffer here would make it stream 1 of the pull PAIR,
        // shadowing the bone-pull slot with garbage.
        void AddConstantVertexBuffer(const Ref<VertexBuffer>& /*vertexBuffer*/) override
        {
        }
        void SetIndexBuffer(const Ref<IndexBuffer>& indexBuffer) override;

        [[nodiscard]] std::span<const Ref<VertexBuffer>> GetVertexBuffers() const override
        {
            return { m_VertexBuffers.GetData(), static_cast<sizet>(m_VertexBuffers.Num()) };
        }
        [[nodiscard]] const Ref<IndexBuffer>& GetIndexBuffer() const override
        {
            return m_IndexBuffer;
        }

        // Diagnostics-only field: a native GL name does not exist here.
        [[nodiscard]] u32 GetRendererID() const override
        {
            return 0;
        }

        [[nodiscard]] RHI::ResourceHandle GetRHIHandle() const override
        {
            return m_RHIHandle.Get();
        }

        // Draw-path conveniences (backend-internal). Const: the draw assembly
        // only reads addresses/handles off the buffers.
        [[nodiscard]] const VulkanVertexBuffer* GetPullVertexBuffer() const;
        // Stream-indexed form for the reserved pull PAIR (ADR item A3):
        // stream 0 = SSBO_VERTEX_PULL (57), stream 1 = SSBO_BONE_PULL (63,
        // MeshSource's bone-influence VB). Returns null past the last stream —
        // the root-data writer maps that to the zero address (warn-once),
        // never an error.
        [[nodiscard]] const VulkanVertexBuffer* GetPullVertexBuffer(sizet streamIndex) const;
        [[nodiscard]] const VulkanIndexBuffer* GetVulkanIndexBuffer() const;

        // The RAW element buffer (RendererAPI::SetVertexArrayIndexBuffer —
        // glVertexArrayElementBuffer's shape, issue #1052), for a VAO minted by
        // CreateVertexArrayHandle whose index arena is a CreateBufferHandle
        // handle rather than an IndexBuffer object. VirtualMeshRegistry's
        // dual-purpose index arena is the tenant.
        //
        // ADR 0011 §5 removes the vertex ATTRIBUTE axis from the PSO — vertex
        // data is pulled through device addresses. The index buffer was never
        // one of those axes: it is not part of VkGraphicsPipelineCreateInfo at
        // all, it is vkCmdBindIndexBuffer3KHR command state. So the pull model does
        // not reach it and this records exactly what GL records.
        //
        // The HANDLE is stored, not the resolved VkBuffer: the arena is
        // re-allocated under the same identity when the page budget changes,
        // and BindIndexBufferFor resolves at draw time so that is picked up
        // without a re-set.
        void SetRawIndexBuffer(RHI::ResourceHandle indexBuffer)
        {
            m_RawIndexBuffer = indexBuffer;
        }
        [[nodiscard]] RHI::ResourceHandle GetRawIndexBuffer() const
        {
            return m_RawIndexBuffer;
        }

#ifdef OLO_DEBUG
        // Leak forensics: who built this VAO (see
        // VulkanRootObjectRegistry::LogSurvivingVertexArrays).
        [[nodiscard]] const std::stacktrace& GetCreationStack() const
        {
            return m_CreationStack;
        }
#endif

      private:
        TArray<Ref<VertexBuffer>> m_VertexBuffers;
        Ref<IndexBuffer> m_IndexBuffer;
        /// Non-owning: the raw index arena's lifetime belongs to whoever minted
        /// the handle (VulkanRawBufferRegistry holds the storage). See
        /// SetRawIndexBuffer.
        RHI::ResourceHandle m_RawIndexBuffer;
        RHI::ScopedResourceHandle m_RHIHandle;
#ifdef OLO_DEBUG
        std::stacktrace m_CreationStack;
#endif
    };
} // namespace OloEngine

#endif // OLO_WITH_VULKAN
