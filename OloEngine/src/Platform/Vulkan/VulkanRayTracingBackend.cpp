#include "OloEnginePCH.h"
#include "Platform/Vulkan/VulkanAddressCommands.h"
#include "Platform/Vulkan/VulkanTrackedAllocation.h"
#include "Platform/Vulkan/VulkanRayTracingBackend.h"
#include "Platform/Vulkan/VulkanQueueSelection.h"

#if OLO_WITH_VULKAN

#include "OloEngine/Memory/AlignmentTemplates.h"
#include "OloEngine/Groom/GroomRayTracingProxy.h"
#include "OloEngine/Renderer/RayTracing/VegetationDiagnostics.h"
#include "OloEngine/Renderer/RayTracing/VegetationPolicy.h"
#include "Platform/Vulkan/VulkanDeferredReclaim.h"
#include "Platform/Vulkan/VulkanFrameArena.h"
#include "Platform/Vulkan/VulkanRendererAPI.h"
#include "Platform/Vulkan/VulkanTransientUpload.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>

namespace OloEngine::RayTracing
{
    namespace
    {
        // VUID-VkAccelerationStructureCreateInfoKHR-offset-03734: an AS's
        // offset within its buffer must be a multiple of 256. We give each AS
        // its own buffer at offset 0, so this is the buffer's own alignment.
        constexpr VkDeviceSize kAccelerationStructureAlignment = 256;

        // Instance data for a TLAS build must be 16-byte aligned
        // (VUID-vkCmdBuildAccelerationStructuresKHR-pInfos-03715).
        constexpr VkDeviceSize kInstanceDataAlignment = 16;

        // One device-local buffer, created with an explicit alignment. Plain
        // vmaCreateBuffer honours only the buffer's own memory requirement,
        // which is how a suballocation lands 16-aligned under a 256-byte
        // requirement — the bug VulkanResourceHeap already paid for once.
        struct DeviceBuffer
        {
            VkBuffer Buffer = VK_NULL_HANDLE;
            VmaAllocation Allocation = VK_NULL_HANDLE;
            VkDeviceSize Size = 0;
            VkDeviceAddress Address = 0;

            [[nodiscard]] bool IsValid() const
            {
                return Buffer != VK_NULL_HANDLE;
            }
        };

        [[nodiscard]] bool CreateDeviceBuffer(VulkanDevice& device, VkDeviceSize size, VkBufferUsageFlags usage,
                                              VkDeviceSize alignment, const char* what, DeviceBuffer& out)
        {
            VkBufferCreateInfo bufferInfo{};
            bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            bufferInfo.size = std::max<VkDeviceSize>(size, 1);
            bufferInfo.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
            bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            // #808: a buffer both queues can reach must be CONCURRENT — the set a
            // compute dispatch touches is not statically known on a bindless
            // backend, so no ownership transfer can cover it. No-op without an
            // async compute queue. See VulkanQueueSelection.h.
            const VulkanQueueSelection::CrossQueueBufferSharing crossQueueSharing;
            crossQueueSharing.ApplyTo(bufferInfo);

            // Pure device-local: no HOST_ACCESS flags at all. Scratch and AS
            // storage are GPU-write-heavy, and a ReBAR placement would be the
            // worst possible home for them.
            VmaAllocationCreateInfo allocInfo{};
            allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
            allocInfo.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

            // Every AS storage, scratch and instance buffer is the ray-tracing scene's (#1342).
            const RendererMemoryOwnerScope memoryOwner("RayTracing", MemoryLifetime::Persistent);
            DeviceBuffer created{};
            if (TrackedVmaCreateBufferWithAlignment(device.GetAllocator(), &bufferInfo, &allocInfo, alignment, &created.Buffer,
                                                    &created.Allocation, nullptr) != VK_SUCCESS)
            {
                OLO_CORE_ERROR("[RayTracing/Vulkan] {} allocation failed ({} bytes)", what, size);
                return false;
            }
            TrackedVmaSetAllocationName(device.GetAllocator(), created.Allocation, what);

            VkBufferDeviceAddressInfo addressInfo{};
            addressInfo.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
            addressInfo.buffer = created.Buffer;
            created.Address = vkGetBufferDeviceAddress(device.GetDevice(), &addressInfo);
            created.Size = bufferInfo.size;
            if (created.Address == 0u)
            {
                // A zero device address is a GPU page fault waiting to happen,
                // not a value to assert on in Debug and ignore in Release.
                OLO_CORE_ERROR("[RayTracing/Vulkan] {} returned a null device address", what);
                VulkanDeferredReclaim::Get().Enqueue(created.Buffer, created.Allocation);
                return false;
            }
            out = created;
            return true;
        }

        void RetireDeviceBuffer(DeviceBuffer& buffer)
        {
            if (buffer.Buffer != VK_NULL_HANDLE)
            {
                VulkanDeferredReclaim::Get().Enqueue(buffer.Buffer, buffer.Allocation);
            }
            buffer = DeviceBuffer{};
        }
    } // namespace

    // -------------------------------------------------------------------------

    class VulkanRayTracingBackend final : public IRayTracingBackend
    {
      public:
        VulkanRayTracingBackend()
        {
            RefreshCapabilities();
        }

        ~VulkanRayTracingBackend() override
        {
            Shutdown();
        }

        [[nodiscard]] Capabilities GetCapabilities() const override
        {
            return m_Capabilities;
        }

        u32 RecordBlasBuilds(std::span<const BlasBuildRequest> requests) override;
        [[nodiscard]] u64 EstimateBlasBytes(GeometryClass geometryClass, u32 vertexCount, u32 vertexStride,
                                            u32 triangleCount) const override;
        [[nodiscard]] bool WasBlasBuildRecorded(const GeometryKey& key) const override
        {
            return std::ranges::find(m_RecordedBuildKeys, key) != m_RecordedBuildKeys.end();
        }
        void RetireBlas(const GeometryKey& key) override;
        void RetireWorld() override;
        [[nodiscard]] bool IsBlasResident(const GeometryKey& key) const override;
        TlasBuildResult RecordTlasBuild(std::span<const InstanceRecord> instances, TlasBuildReason requested) override;
        [[nodiscard]] u64 GetTlasDeviceAddress() const override;
        void RecordBuildToReadBarrier() override;
        void RecordDeformToBuildBarrier() override;
        void PublishStats(SceneStats& stats) const override;
        void Shutdown() override;

      private:
        struct BlasEntry
        {
            VkAccelerationStructureKHR Handle = VK_NULL_HANDLE;
            DeviceBuffer Storage;
            VkDeviceAddress Address = 0;
            VkDeviceSize BuiltSize = 0;     ///< Size the build was sized for.
            VkDeviceSize CompactedSize = 0; ///< 0 until the query resolves.
            GeometryClass Class = GeometryClass::Unsupported;
            bool AllowsUpdate = false;
            // The structure was CREATED and a build command was actually
            // recorded for it. Creation alone is not enough: if scratch
            // allocation fails after the handles exist, an unbuilt structure
            // would otherwise be reported resident and a TLAS instance would
            // reference uninitialised memory — undefined, and silent.
            bool Built = false;
            bool Vegetation = false;
            bool Groom = false;
            // Compaction is a multi-frame handshake so nothing ever waits:
            // NotRequested -> SizeQueryPending -> ReadyToCompact -> Compacted.
            enum class Compaction : u8
            {
                NotRequested,
                SizeQueryPending,
                Compacted,
            } CompactionState = Compaction::NotRequested;
            u32 QuerySlot = std::numeric_limits<u32>::max();
            // Which recording generation stamped the size query. A query may
            // not be READ until its vkCmdResetQueryPool has actually
            // EXECUTED — reading an uninitialised query is
            // VUID-vkGetQueryPoolResults-None-09401, and WITH_AVAILABILITY
            // does not excuse it: availability answers "has the write
            // finished", not "was this slot ever reset". The reset is recorded
            // into the same command buffer as the build, so the earliest legal
            // read is a later frame.
            u64 QueryRecordedAt = 0;
        };

        void RefreshCapabilities();
        [[nodiscard]] VkCommandBuffer AcquireCommandBuffer();
        [[nodiscard]] bool EnsureScratch(VkDeviceSize bytes);
        void EnsureQueryPool();
        void ResolveFinishedCompactions(VkCommandBuffer cmd);
        void DestroyBlasEntry(BlasEntry& entry);
        [[nodiscard]] u32 AcquireQuerySlot();

        Capabilities m_Capabilities{};
        std::unordered_map<GeometryKey, BlasEntry, GeometryKeyHash> m_Blas;
        std::vector<GeometryKey> m_RecordedBuildKeys;
        // Size-query answers by build shape (#1533): QueryBuildSizes.
        struct SizeKey
        {
            u32 Flags = 0u;
            u32 MaxVertex = 0u;
            u32 Stride = 0u;
            u32 Triangles = 0u;
            auto operator<=>(const SizeKey&) const = default;
        };
        [[nodiscard]] VkAccelerationStructureBuildSizesInfoKHR QueryBuildSizes(
            VulkanDevice& device, const VkAccelerationStructureBuildGeometryInfoKHR& build, u32 primitiveCount) const;
        mutable std::map<SizeKey, VkAccelerationStructureBuildSizesInfoKHR> m_SizeCache;
        mutable std::mutex m_SizeCacheMutex;

        DeviceBuffer m_Scratch;
        VkDeviceSize m_ScratchAlignment = 256;

        VkQueryPool m_CompactionQueryPool = VK_NULL_HANDLE;
        static constexpr u32 kCompactionQuerySlots = 256;
        std::vector<GeometryKey> m_QuerySlotOwner;
        std::vector<u32> m_FreeQuerySlots;

        VkAccelerationStructureKHR m_Tlas = VK_NULL_HANDLE;
        DeviceBuffer m_TlasStorage;
        // Finding: one persistent instance buffer rewritten every frame is the
        // cross-frame version of the last-write-wins archetype
        // (vulkan-command-ordered-buffer-writes.md). With two frames in
        // flight, frame N's copy can execute while frame N-1's TLAS build is
        // still reading, and an intra-command-buffer barrier says nothing
        // about that. A ring of kFramesInFlight buffers gives frame N and
        // frame N-1 different memory; frame N and N-2 share, and N-2's fence
        // has been waited by then — the same contract deferred reclaim uses.
        static constexpr u32 kFramesInFlight = 2;
        std::array<DeviceBuffer, kFramesInFlight> m_TlasInstances;
        VkDeviceAddress m_TlasAddress = 0;
        u32 m_TlasCapacity = 0;
        // The primitiveCount the CURRENT TLAS was last built with. The
        // storage is sized for a count, so a different one, smaller as much
        // as larger, takes a new structure instead of the old one's memory.
        u32 m_TlasBuiltPrimitiveCount = 0;
        // The last RecordTlasBuild recorded a build into m_Tlas. False
        // withholds the address: m_Tlas is then unbuilt, or names BLASes that
        // may have been retired since (#2130).
        bool m_TlasCurrent = false;
        bool m_TlasCreationFailureReported = false;

        // Set whenever a build was recorded this frame, cleared by the
        // barrier. A read without a preceding barrier is the silent,
        // intermittent failure the RenderGraph hazard exists to prevent, so
        // the barrier is emitted whenever anything was built even if the graph
        // forgets to ask.
        bool m_BuildsPendingBarrier = false;

        u32 m_FrameCompactions = 0;
        // Counted HERE, not by the caller. RecordBlasBuilds returns a bare
        // count while skipping arbitrary entries (a zero-size query, a failed
        // allocation), so crediting m_PendingBuilds[0..recorded) positionally
        // attributes the wrong reasons whenever anything was skipped. Only
        // this class knows which requests actually reached the command buffer.
        u32 m_FrameBlasBuilds = 0;
        u32 m_FrameBlasRefits = 0;
        // TLAS instances dropped because their BLAS was not resident —
        // usually created-but-not-yet-built. Reset with the other frame
        // tallies and published into FrameCounters::InstancesSkipped.
        u32 m_FrameInstancesSkipped = 0;
        // Advances once per RecordBlasBuilds call, i.e. once per frame that
        // reaches the RT scene. Only used to hold a compacted-size query back
        // until the command buffer that reset it has retired — the same
        // frames-in-flight separation VulkanDeferredReclaim uses, for the same
        // reason.
        u64 m_RecordGeneration = 0;
        static constexpr u64 kQueryReadDelayFrames = 2;
    };

    // -------------------------------------------------------------------------

    void VulkanRayTracingBackend::RefreshCapabilities()
    {
        m_Capabilities = Capabilities{};
        auto* device = VulkanDevice::Get();
        if (device == nullptr)
        {
            m_Capabilities.Reason = UnsupportedReason::NoDevice;
            return;
        }
        m_Capabilities.Supported = device->IsRayQueryEnabled();
        m_Capabilities.RayTracingPipeline = device->IsRayTracingPipelineEnabled();
        m_Capabilities.Reason = device->GetRayTracingUnsupportedReason();
        m_Capabilities.Properties = device->GetRayTracingProperties();
        m_ScratchAlignment = std::max<VkDeviceSize>(m_Capabilities.Properties.MinScratchOffsetAlignment, 256);
    }

    VkCommandBuffer VulkanRayTracingBackend::AcquireCommandBuffer()
    {
        // Only a live frame recording will do. TryGetRecordingVulkanAPI is the
        // sanctioned probe — it answers non-null exactly when the process
        // backend is Vulkan AND a frame command buffer is open, which is the
        // pair of conditions a raw GetAPI() static_cast gets wrong.
        VulkanRendererAPI* api = VulkanUpload::TryGetRecordingVulkanAPI();
        if (api == nullptr)
        {
            return VK_NULL_HANDLE;
        }
        return api->BeginAccelerationStructureRecording();
    }

    bool VulkanRayTracingBackend::EnsureScratch(VkDeviceSize bytes)
    {
        if (bytes == 0)
        {
            return true;
        }
        if (m_Scratch.IsValid() && m_Scratch.Size >= bytes)
        {
            return true;
        }
        auto* device = VulkanDevice::Get();
        if (device == nullptr)
        {
            return false;
        }
        // Grow geometrically and keep the pool: a scratch buffer resized every
        // frame is a per-frame allocation with extra steps.
        const VkDeviceSize target = std::max<VkDeviceSize>(bytes, m_Scratch.Size * 2);
        RetireDeviceBuffer(m_Scratch);
        return CreateDeviceBuffer(*device, target,
                                  VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, m_ScratchAlignment,
                                  "RayTracing/BuildScratch", m_Scratch);
    }

    void VulkanRayTracingBackend::EnsureQueryPool()
    {
        if (m_CompactionQueryPool != VK_NULL_HANDLE)
        {
            return;
        }
        auto* device = VulkanDevice::Get();
        if (device == nullptr)
        {
            return;
        }
        // VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR has no
        // representation in RHI::QueryType, and widening that neutral enum
        // would leak a Vulkan-only concept into the RHI with no OpenGL arm.
        // So this pool is owned here and handed to deferred reclaim at
        // teardown.
        VkQueryPoolCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        info.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
        info.queryCount = kCompactionQuerySlots;
        if (vkCreateQueryPool(device->GetDevice(), &info, nullptr, &m_CompactionQueryPool) != VK_SUCCESS)
        {
            OLO_CORE_WARN("[RayTracing/Vulkan] compaction query pool creation failed — BLASes will not compact");
            m_CompactionQueryPool = VK_NULL_HANDLE;
            return;
        }
        m_QuerySlotOwner.assign(kCompactionQuerySlots, GeometryKey{});
        m_FreeQuerySlots.resize(kCompactionQuerySlots);
        for (u32 i = 0; i < kCompactionQuerySlots; ++i)
        {
            m_FreeQuerySlots[i] = kCompactionQuerySlots - 1u - i;
        }
    }

    u32 VulkanRayTracingBackend::AcquireQuerySlot()
    {
        if (m_FreeQuerySlots.empty())
        {
            return std::numeric_limits<u32>::max();
        }
        const u32 slot = m_FreeQuerySlots.back();
        m_FreeQuerySlots.pop_back();
        return slot;
    }

    u32 VulkanRayTracingBackend::RecordBlasBuilds(std::span<const BlasBuildRequest> requests)
    {
        m_RecordedBuildKeys.clear();
        if (!m_Capabilities.Supported)
        {
            return 0;
        }
        auto* device = VulkanDevice::Get();
        // Cleared BEFORE the guard below: RayTracingScene::Update calls
        // PublishStats whether or not this returned early, so a counter left
        // behind by a frame that could not record would be added to the next
        // frame's freshly reset statistics.
        m_FrameInstancesSkipped = 0;

        const VkCommandBuffer cmd = AcquireCommandBuffer();
        if (device == nullptr || cmd == VK_NULL_HANDLE)
        {
            return 0;
        }
        EnsureQueryPool();
        ++m_RecordGeneration;
        m_FrameBlasBuilds = 0;
        m_FrameBlasRefits = 0;

        // A frame with nothing to build is exactly when a pending
        // compacted-size query is most likely to have resolved, so the poll
        // runs before the early-out rather than after it. Returning here
        // without it is how compaction silently never happens in a scene that
        // has stopped changing — which is every scene, most of the time.
        if (requests.empty())
        {
            ResolveFinishedCompactions(cmd);
            return 0;
        }

        // Two passes: size everything first so one scratch buffer can serve
        // the whole batch, then record every build into one
        // vkCmdBuildAccelerationStructuresKHR call.
        struct Pending
        {
            const BlasBuildRequest* Request = nullptr;
            VkAccelerationStructureGeometryKHR Geometry{};
            VkAccelerationStructureBuildRangeInfoKHR Range{};
            VkAccelerationStructureBuildGeometryInfoKHR Build{};
            VkDeviceSize ScratchOffset = 0;
            bool IsUpdate = false;
        };
        std::vector<Pending> pending;
        pending.reserve(requests.size());

        VkDeviceSize scratchTotal = 0;
        u64 vegetationBytes = 0u;
        u64 groomBytes = 0u;
        for (const auto& [key, entry] : m_Blas)
        {
            static_cast<void>(key);
            if (entry.Vegetation)
                vegetationBytes += entry.Storage.Size;
            if (entry.Groom)
                groomBytes += entry.Storage.Size;
        }
        VegetationFrameBudget vegetationWork = VegetationFrameBudget::Scaled(VegetationDiagnostics::GetBudgetScale());
        // The groom proxies' own per-frame conversion budget is spent at the
        // PRODUCER (GroomSurfaceCache), which knows the real triangle count
        // before any buffer exists. What is left for here is the one thing
        // only the device knows: how many BYTES a built structure occupies.
        GroomProxyFrameBudget groomWork;
        for (const BlasBuildRequest& request : requests)
        {
            // Retries also consume AS work, independently of this frame's
            // deformation dispatches. Never let a partially warmed scene
            // turn the retry queue into unbounded vegetation builds.
            if (request.Vegetation && !vegetationWork.Reserve(request.VertexCount, request.IndexCount / 3u))
                continue;
            if (request.Groom && !groomWork.Reserve(request.VertexCount, request.IndexCount / 3u))
                continue;
            Pending item{};
            item.Request = &request;

            item.Geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
            item.Geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
            // Always OPAQUE here, and opacity decided per INSTANCE instead.
            //
            // A BLAS is shared by every instance of a mesh, but "is this
            // alpha-tested" is a property of the instance's MATERIAL — the
            // same mesh can be an opaque wall in one entity and a cutout in
            // another. Baking the answer into the geometry would force two
            // BLASes for one mesh. VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR /
            // FORCE_NO_OPAQUE_BIT_KHR override this flag per instance, so one
            // structure serves both uses and the Masked class expresses itself
            // where it belongs: on the instance.
            item.Geometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;

            VkAccelerationStructureGeometryTrianglesDataKHR& triangles = item.Geometry.geometry.triangles;
            triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
            triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
            triangles.vertexData.deviceAddress = request.VertexAddress;
            triangles.vertexStride = request.VertexStride;
            // maxVertex is the highest vertex index this build will ADDRESS,
            // and the address of index i is
            // `vertexData + vertexStride * (firstVertex + i)`. A submesh sits
            // at BaseVertex within a shared stream, so the highest addressed
            // index is BaseVertex + VertexCount - 1, not VertexCount - 1 —
            // getting this wrong under-declares the range for every submesh
            // that is not the first in its mesh.
            triangles.maxVertex =
                request.VertexCount > 0 ? static_cast<u32>(request.BaseVertex) + request.VertexCount - 1u : 0u;
            triangles.indexType = VK_INDEX_TYPE_UINT32;
            triangles.indexData.deviceAddress = request.IndexAddress;
            triangles.transformData.deviceAddress = 0;

            item.Range.primitiveCount = request.TriangleCount();
            item.Range.primitiveOffset = request.FirstIndex * static_cast<u32>(sizeof(u32));
            // firstVertex is ZERO, and that is not an omission.
            //
            // The builder addresses the vertex for index value `i` at
            // `vertexData + vertexStride * (firstVertex + i)`, so firstVertex
            // is only an offset to add when the index buffer holds
            // SUBMESH-LOCAL indices. In this engine a shared mesh source's
            // indices are GLOBAL — absolute into the whole vertex array — and
            // `m_BaseVertex` describes where the submesh's vertices START
            // rather than a value the indices still need. AnimatedModel's
            // submesh split is the proof in the other direction: extracting a
            // submesh into its own mesh rewrites every index as
            // `orig - m_BaseVertex` and then sets m_BaseVertex = 0.
            //
            // Passing BaseVertex here applied the offset TWICE. It was
            // invisible while only MeshComponent geometry was staged, because
            // a single-submesh source has BaseVertex 0; staging ModelComponent
            // submeshes (5f25e886f) brought in sources with 25 submeshes whose
            // BaseVertex runs into six figures, and Sponza's last submesh then
            // addressed vertex 195107 of 192492 — a GPU page fault reported as
            // "READ of invalid address", with every earlier submesh silently
            // tracing the wrong triangles.
            //
            // maxVertex above stays BaseVertex + VertexCount - 1: with global
            // indices that IS the highest value this build can address.
            item.Range.firstVertex = 0;
            item.Range.transformOffset = 0;

            const bool wantsUpdate = UpdatePolicyFor(request.Class) == UpdatePolicy::RefitOrRebuild;
            item.Build.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
            item.Build.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
            // ALLOW_COMPACTION and ALLOW_UPDATE are mutually exclusive here by
            // construction, not by convention: a compacted AS cannot be
            // refitted, so a class that refits never asks to compact.
            item.Build.flags = wantsUpdate ? VkBuildAccelerationStructureFlagsKHR{
                VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR |
                VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR
            }
                                           : VkBuildAccelerationStructureFlagsKHR{ VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR | VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR };
            item.Build.geometryCount = 1;
            item.Build.pGeometries = &item.Geometry;

            auto existing = m_Blas.find(request.Key);
            item.IsUpdate = request.Reason == BuildReason::DeformedRefit && existing != m_Blas.end() &&
                            existing->second.Handle != VK_NULL_HANDLE && existing->second.AllowsUpdate;
            item.Build.mode = item.IsUpdate ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR
                                            : VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;

            const VkAccelerationStructureBuildSizesInfoKHR sizes = QueryBuildSizes(*device, item.Build, item.Range.primitiveCount);
            if (sizes.accelerationStructureSize == 0)
            {
                continue;
            }
            const u64 previousVegetationBytes = existing != m_Blas.end() && existing->second.Vegetation
                                                    ? existing->second.Storage.Size
                                                    : 0u;
            if (request.Vegetation && !item.IsUpdate &&
                sizes.accelerationStructureSize >
                    VegetationPolicy::RoomUnder(VegetationPolicy::AccelerationByteLimit(VegetationDiagnostics::GetMemoryScale()),
                                                vegetationBytes - previousVegetationBytes))
                continue;
            const u64 previousGroomBytes =
                existing != m_Blas.end() && existing->second.Groom ? existing->second.Storage.Size : 0u;
            if (request.Groom && !item.IsUpdate &&
                sizes.accelerationStructureSize >
                    GroomProxyPolicy::AccelerationStructureBytes - (groomBytes - previousGroomBytes))
                continue;

            if (item.IsUpdate)
            {
                item.Build.srcAccelerationStructure = existing->second.Handle;
                item.Build.dstAccelerationStructure = existing->second.Handle;
            }
            else
            {
                // A fresh AS. The old one, if any, is retired only after this
                // succeeds, so a failed allocation leaves the previous
                // structure traceable rather than blanking the object.
                DeviceBuffer storage{};
                if (!CreateDeviceBuffer(*device, sizes.accelerationStructureSize,
                                        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR,
                                        kAccelerationStructureAlignment, "RayTracing/BLAS", storage))
                {
                    continue;
                }
                VkAccelerationStructureCreateInfoKHR createInfo{};
                createInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
                createInfo.buffer = storage.Buffer;
                createInfo.offset = 0;
                createInfo.size = sizes.accelerationStructureSize;
                createInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
                VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
                if (vkCreateAccelerationStructureKHR(device->GetDevice(), &createInfo, nullptr, &handle) != VK_SUCCESS)
                {
                    RetireDeviceBuffer(storage);
                    continue;
                }

                BlasEntry& entry = m_Blas[request.Key];
                DestroyBlasEntry(entry);
                entry.Handle = handle;
                entry.Storage = storage;
                entry.BuiltSize = sizes.accelerationStructureSize;
                entry.Class = request.Class;
                entry.AllowsUpdate = wantsUpdate;
                entry.Built = false;
                entry.Vegetation = request.Vegetation;
                entry.Groom = request.Groom;
                vegetationBytes = vegetationBytes - previousVegetationBytes +
                                  (request.Vegetation ? sizes.accelerationStructureSize : 0u);
                groomBytes =
                    groomBytes - previousGroomBytes + (request.Groom ? sizes.accelerationStructureSize : 0u);
                entry.CompactionState = BlasEntry::Compaction::NotRequested;

                VkAccelerationStructureDeviceAddressInfoKHR addressInfo{};
                addressInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
                addressInfo.accelerationStructure = handle;
                entry.Address = vkGetAccelerationStructureDeviceAddressKHR(device->GetDevice(), &addressInfo);

                item.Build.dstAccelerationStructure = handle;
            }

            item.ScratchOffset = scratchTotal;
            const VkDeviceSize scratchNeeded =
                item.IsUpdate ? sizes.updateScratchSize : sizes.buildScratchSize;
            scratchTotal = Align(scratchTotal + scratchNeeded, m_ScratchAlignment);
            pending.push_back(item);
        }

        if (pending.empty() || !EnsureScratch(scratchTotal))
        {
            ResolveFinishedCompactions(cmd);
            return 0;
        }

        // The scratch base is already aligned by the allocation; each offset
        // was rounded to the same alignment as it was accumulated.
        std::vector<VkAccelerationStructureBuildGeometryInfoKHR> buildInfos;
        std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> rangePointers;
        buildInfos.reserve(pending.size());
        rangePointers.reserve(pending.size());
        for (Pending& item : pending)
        {
            item.Build.scratchData.deviceAddress = m_Scratch.Address + item.ScratchOffset;
            // pGeometries must still point at storage that outlives the call;
            // `pending` owns it and is alive for the whole recording.
            item.Build.pGeometries = &item.Geometry;
            buildInfos.push_back(item.Build);
            rangePointers.push_back(&item.Range);
        }

        vkCmdBuildAccelerationStructuresKHR(cmd, static_cast<u32>(buildInfos.size()), buildInfos.data(),
                                            rangePointers.data());
        m_BuildsPendingBarrier = true;
        // Only now is a structure traceable. Anything that fell out of the
        // sizing loop above never reaches this line and stays non-resident.
        for (const Pending& item : pending)
        {
            m_RecordedBuildKeys.push_back(item.Request->Key);
            if (auto found = m_Blas.find(item.Request->Key); found != m_Blas.end())
            {
                found->second.Built = true;
            }
            if (item.IsUpdate)
            {
                ++m_FrameBlasRefits;
            }
            else
            {
                ++m_FrameBlasBuilds;
            }
        }

        // Compaction size queries need the builds to have completed, so they
        // are separated by a build->build barrier and stamped in the same
        // command buffer. The RESULT is read a later frame, never waited on.
        if (m_CompactionQueryPool != VK_NULL_HANDLE)
        {
            std::vector<VkAccelerationStructureKHR> toQuery;
            std::vector<u32> slots;
            for (const Pending& item : pending)
            {
                if (item.IsUpdate || !AllowsCompaction(item.Request->Class))
                {
                    continue;
                }
                auto found = m_Blas.find(item.Request->Key);
                if (found == m_Blas.end() || found->second.CompactionState != BlasEntry::Compaction::NotRequested)
                {
                    continue;
                }
                const u32 slot = AcquireQuerySlot();
                if (slot == std::numeric_limits<u32>::max())
                {
                    break; // Pool exhausted this frame; the BLAS simply stays uncompacted.
                }
                found->second.QuerySlot = slot;
                found->second.CompactionState = BlasEntry::Compaction::SizeQueryPending;
                found->second.QueryRecordedAt = m_RecordGeneration;
                m_QuerySlotOwner[slot] = item.Request->Key;
                toQuery.push_back(found->second.Handle);
                slots.push_back(slot);
            }
            if (!toQuery.empty())
            {
                VkMemoryBarrier2 barrier{};
                barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
                barrier.srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
                barrier.srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
                barrier.dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
                barrier.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
                VkDependencyInfo dep{};
                dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
                dep.memoryBarrierCount = 1;
                dep.pMemoryBarriers = &barrier;
                vkCmdPipelineBarrier2(cmd, &dep);

                // Reset immediately before the write: reading a slot that was
                // never reset is undefined, and vkCmdResetQueryPool is illegal
                // inside a render-pass instance (we are outside one here).
                for (const u32 slot : slots)
                {
                    vkCmdResetQueryPool(cmd, m_CompactionQueryPool, slot, 1);
                }
                for (sizet i = 0; i < toQuery.size(); ++i)
                {
                    vkCmdWriteAccelerationStructuresPropertiesKHR(
                        cmd, 1, &toQuery[i], VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR,
                        m_CompactionQueryPool, slots[i]);
                }
            }
        }

        ResolveFinishedCompactions(cmd);
        return static_cast<u32>(pending.size());
    }

    void VulkanRayTracingBackend::ResolveFinishedCompactions(VkCommandBuffer cmd)
    {
        if (m_CompactionQueryPool == VK_NULL_HANDLE)
        {
            return;
        }
        auto* device = VulkanDevice::Get();
        if (device == nullptr)
        {
            return;
        }
        m_FrameCompactions = 0;
        for (auto& [key, entry] : m_Blas)
        {
            if (entry.CompactionState != BlasEntry::Compaction::SizeQueryPending ||
                entry.QuerySlot == std::numeric_limits<u32>::max())
            {
                continue;
            }
            // Not yet legal to read: the reset for this slot is still in a
            // command buffer that may not have executed. Reading it anyway is
            // VUID-vkGetQueryPoolResults-None-09401 — which is a validation
            // error rather than a hang only because we never pass the WAIT
            // bit.
            if (m_RecordGeneration < entry.QueryRecordedAt + kQueryReadDelayFrames)
            {
                continue;
            }
            // WITH_AVAILABILITY and no WAIT bit: this is a poll. A blocking
            // read here would be the device idle this subsystem is forbidden
            // from taking, and on a slot whose write has not executed it would
            // never return at all.
            struct
            {
                u64 Size;
                u64 Available;
            } result{ 0, 0 };
            const VkResult status = vkGetQueryPoolResults(device->GetDevice(), m_CompactionQueryPool, entry.QuerySlot, 1,
                                                          sizeof(result), &result, sizeof(result),
                                                          VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
            if (status != VK_SUCCESS || result.Available == 0 || result.Size == 0)
            {
                continue;
            }

            // A compaction that would not shrink the structure is not worth a
            // copy and a second allocation.
            if (result.Size >= entry.BuiltSize)
            {
                entry.CompactionState = BlasEntry::Compaction::Compacted;
                m_FreeQuerySlots.push_back(entry.QuerySlot);
                m_QuerySlotOwner[entry.QuerySlot] = GeometryKey{};
                entry.QuerySlot = std::numeric_limits<u32>::max();
                continue;
            }

            DeviceBuffer compactedStorage{};
            if (!CreateDeviceBuffer(*device, result.Size, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR,
                                    kAccelerationStructureAlignment, "RayTracing/BLAS(compacted)", compactedStorage))
            {
                continue;
            }
            VkAccelerationStructureCreateInfoKHR createInfo{};
            createInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
            createInfo.buffer = compactedStorage.Buffer;
            createInfo.offset = 0;
            createInfo.size = result.Size;
            createInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
            VkAccelerationStructureKHR compacted = VK_NULL_HANDLE;
            if (vkCreateAccelerationStructureKHR(device->GetDevice(), &createInfo, nullptr, &compacted) != VK_SUCCESS)
            {
                RetireDeviceBuffer(compactedStorage);
                continue;
            }

            VkCopyAccelerationStructureInfoKHR copyInfo{};
            copyInfo.sType = VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR;
            copyInfo.src = entry.Handle;
            copyInfo.dst = compacted;
            copyInfo.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;
            vkCmdCopyAccelerationStructureKHR(cmd, &copyInfo);

            // Retire the source AFTER the copy is recorded, and the AS handle
            // BEFORE its backing buffer — deferred reclaim destroys in
            // insertion order within a generation, and freeing the memory
            // under a live structure is a use-after-free inside the driver.
            VulkanDeferredReclaim::Get().Enqueue(entry.Handle);
            RetireDeviceBuffer(entry.Storage);

            entry.Handle = compacted;
            entry.Storage = compactedStorage;
            entry.CompactedSize = result.Size;
            entry.CompactionState = BlasEntry::Compaction::Compacted;

            VkAccelerationStructureDeviceAddressInfoKHR addressInfo{};
            addressInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
            addressInfo.accelerationStructure = compacted;
            entry.Address = vkGetAccelerationStructureDeviceAddressKHR(device->GetDevice(), &addressInfo);

            m_FreeQuerySlots.push_back(entry.QuerySlot);
            m_QuerySlotOwner[entry.QuerySlot] = GeometryKey{};
            entry.QuerySlot = std::numeric_limits<u32>::max();
            ++m_FrameCompactions;
            m_BuildsPendingBarrier = true;
        }
    }

    void VulkanRayTracingBackend::DestroyBlasEntry(BlasEntry& entry)
    {
        if (entry.Handle != VK_NULL_HANDLE)
        {
            VulkanDeferredReclaim::Get().Enqueue(entry.Handle);
            entry.Handle = VK_NULL_HANDLE;
        }
        RetireDeviceBuffer(entry.Storage);
        if (entry.QuerySlot != std::numeric_limits<u32>::max())
        {
            m_FreeQuerySlots.push_back(entry.QuerySlot);
            if (entry.QuerySlot < m_QuerySlotOwner.size())
            {
                m_QuerySlotOwner[entry.QuerySlot] = GeometryKey{};
            }
            entry.QuerySlot = std::numeric_limits<u32>::max();
            entry.QueryRecordedAt = 0;
        }
        entry.Address = 0;
        entry.BuiltSize = 0;
        entry.CompactedSize = 0;
        entry.CompactionState = BlasEntry::Compaction::NotRequested;
    }

    u64 VulkanRayTracingBackend::EstimateBlasBytes(GeometryClass geometryClass, u32 vertexCount, u32 vertexStride,
                                                   u32 triangleCount) const
    {
        auto* device = VulkanDevice::Get();
        if (!m_Capabilities.Supported || device == nullptr || vertexCount == 0u || triangleCount == 0u)
            return 0u;
        // The same description RecordBlasBuilds sizes a build with, minus the
        // addresses, which the size query ignores.
        const bool wantsUpdate = UpdatePolicyFor(geometryClass) == UpdatePolicy::RefitOrRebuild;
        VkAccelerationStructureGeometryKHR geometry{};
        geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        geometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
        VkAccelerationStructureGeometryTrianglesDataKHR& triangles = geometry.geometry.triangles;
        triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
        triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        triangles.vertexStride = vertexStride;
        triangles.maxVertex = vertexCount - 1u;
        triangles.indexType = VK_INDEX_TYPE_UINT32;
        VkAccelerationStructureBuildGeometryInfoKHR build{};
        build.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
        build.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        build.flags = wantsUpdate ? VkBuildAccelerationStructureFlagsKHR{ VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR |
                                                                          VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR }
                                  : VkBuildAccelerationStructureFlagsKHR{ VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR |
                                                                          VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR };
        build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        build.geometryCount = 1;
        build.pGeometries = &geometry;
        return QueryBuildSizes(*device, build, triangleCount).accelerationStructureSize;
    }

    VkAccelerationStructureBuildSizesInfoKHR VulkanRayTracingBackend::QueryBuildSizes(
        VulkanDevice& device, const VkAccelerationStructureBuildGeometryInfoKHR& build, u32 primitiveCount) const
    {
        // Cached by build shape (#1533): the size query is a driver call, and
        // ~650 vegetation refits a frame asked it the same few questions --
        // most of the 13.8 ms RayTracingScene::Update cost with the lawn in.
        // Every engine build is one opaque R32G32B32 / UINT32 triangle
        // geometry, so flags, range, stride and count decide the answer; the
        // query ignores mode and addresses.
        const auto& triangles = build.pGeometries[0].geometry.triangles;
        const SizeKey key{ static_cast<u32>(build.flags), triangles.maxVertex, static_cast<u32>(triangles.vertexStride),
                           primitiveCount };
        {
            std::scoped_lock lock(m_SizeCacheMutex);
            if (const auto found = m_SizeCache.find(key); found != m_SizeCache.end())
                return found->second;
        }
        VkAccelerationStructureBuildSizesInfoKHR sizes{};
        sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
        vkGetAccelerationStructureBuildSizesKHR(device.GetDevice(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                                &build, &primitiveCount, &sizes);
        std::scoped_lock lock(m_SizeCacheMutex);
        if (m_SizeCache.size() >= 16384u)
            m_SizeCache.clear(); // a scene of many distinct meshes: bounded, not lost
        m_SizeCache.emplace(key, sizes);
        return sizes;
    }

    void VulkanRayTracingBackend::RetireBlas(const GeometryKey& key)
    {
        auto found = m_Blas.find(key);
        if (found == m_Blas.end())
        {
            return;
        }
        DestroyBlasEntry(found->second);
        m_Blas.erase(found);
    }

    bool VulkanRayTracingBackend::IsBlasResident(const GeometryKey& key) const
    {
        const auto found = m_Blas.find(key);
        return found != m_Blas.end() && found->second.Handle != VK_NULL_HANDLE && found->second.Address != 0u &&
               found->second.Built;
    }

    TlasBuildResult VulkanRayTracingBackend::RecordTlasBuild(std::span<const InstanceRecord> instances,
                                                             TlasBuildReason requested)
    {
        // Current again only at the end, once the build is in the command
        // buffer. Every early return below leaves the address withheld: the
        // TLAS that is still there was built over an earlier set of BLASes.
        m_TlasCurrent = false;
        if (!m_Capabilities.Supported)
        {
            return { requested, false };
        }
        auto* device = VulkanDevice::Get();
        const VkCommandBuffer cmd = AcquireCommandBuffer();
        if (device == nullptr || cmd == VK_NULL_HANDLE)
        {
            return { requested, false };
        }

        const u32 instanceCount = static_cast<u32>(instances.size());
        // The storage cannot hold more than the current TLAS was sized for,
        // and a TLAS that has never been built has none. Promote rather than
        // fail — the caller is told what was actually recorded.
        TlasBuildReason used = requested;
        if (m_Tlas == VK_NULL_HANDLE || instanceCount > m_TlasCapacity)
        {
            used = m_Tlas == VK_NULL_HANDLE ? TlasBuildReason::FirstBuild : TlasBuildReason::InstanceCountGrew;
        }
        // A compaction this frame MOVED a BLAS: the compacted copy has a
        // different device address, and the structure the old address names is
        // already on the reclaim queue. Every instance referencing it has to
        // be re-emitted against the new address before the old one is
        // destroyed, so a compaction forces a rebuild rather than a refit.
        // The caller cannot know this happened — compaction is entirely the
        // backend's business — which is why the promotion lives here.
        else if (m_FrameCompactions > 0 && used == TlasBuildReason::Update)
        {
            used = TlasBuildReason::TopologyChanged;
        }

        // The instance array is staged into a buffer written this frame and
        // read by this frame's build. It is reallocated whenever the count
        // grows rather than being one persistent buffer rewritten in place:
        // "same buffer written more than once per frame with work recorded
        // between the writes" is exactly the last-write-wins archetype
        // vulkan-command-ordered-buffer-writes.md is about, and an AS build
        // consumes its instance data on the GPU at build time.
        const VkDeviceSize instanceBytes =
            std::max<VkDeviceSize>(instanceCount * sizeof(VkAccelerationStructureInstanceKHR), 1);
        // See the member's comment: this frame writes a DIFFERENT buffer from
        // the one the previous frame's build may still be reading.
        DeviceBuffer& instanceBuffer = m_TlasInstances[m_RecordGeneration % kFramesInFlight];
        if (!instanceBuffer.IsValid() || instanceBuffer.Size < instanceBytes)
        {
            RetireDeviceBuffer(instanceBuffer);
            if (!CreateDeviceBuffer(*device, instanceBytes,
                                    VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                                        VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                    kInstanceDataAlignment, "RayTracing/TLASInstances", instanceBuffer))
            {
                return { used, false };
            }
        }

        std::vector<VkAccelerationStructureInstanceKHR> packed;
        packed.reserve(instanceCount);
        for (const InstanceRecord& record : instances)
        {
            const auto found = m_Blas.find(record.Geometry);
            // The SAME residency test IsBlasResident applies, and for the
            // reason BlasEntry::Built already states: a structure that has been
            // CREATED holds a valid device address while its memory is still
            // uninitialised, and a TLAS instance referencing one makes
            // traversal read whatever that memory happens to be. Checking the
            // address alone accepts exactly that structure.
            //
            // It stayed harmless while a scene held two static BLAS. Once
            // ModelComponent submeshes stage into the canonical scene
            // (5f25e886f) a scene switch creates a couple of dozen in one
            // frame, and every path that drops an item after its handle exists
            // — a scratch allocation that could not grow, a size query that
            // failed, a compaction in flight — leaves a created-but-unbuilt
            // entry behind for this loop to find. The result was a GPU page
            // fault ("READ of invalid address") inside traversal, which no
            // validation layer can see: referencing an unbuilt structure is
            // legal API usage, just meaningless.
            if (found == m_Blas.end() || !found->second.Built || found->second.Handle == VK_NULL_HANDLE ||
                found->second.Address == 0u)
            {
                // Counted, never silent: an instance the tracer cannot see is
                // indistinguishable from one it traced unless it is tallied.
                ++m_FrameInstancesSkipped;
                continue;
            }
            VkAccelerationStructureInstanceKHR out{};
            // GPUSceneTransform IS VkTransformMatrixKHR's layout — three
            // row-major vec4s. Copying the twelve floats straight across is
            // deliberate; going via glm::mat4 is how a transpose gets in.
            std::memcpy(&out.transform.matrix[0][0], &record.Transform[0].x, sizeof(f32) * 12);
            out.instanceCustomIndex = record.CustomIndex & kMaxInstanceCustomIndex;
            out.mask = record.Mask;
            out.instanceShaderBindingTableRecordOffset = 0;
            out.flags = record.ForceOpaque ? VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR
                                           : VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR;
            out.accelerationStructureReference = found->second.Address;
            packed.push_back(out);
        }

        if (!packed.empty())
        {
            // Stage through the frame arena and copy in COMMAND ORDER, so the
            // build reads the bytes this frame recorded rather than whatever a
            // mapped write left behind.
            const auto staged = VulkanFrameArena::Get().Push(
                packed.data(), packed.size() * sizeof(VkAccelerationStructureInstanceKHR), kInstanceDataAlignment,
                VulkanFrameArenaConsumer::RayTracingStaging);
            // #1179: Push() already handed back the staged range's device
            // address, so the slot's VkBuffer (and its offset arithmetic) drop
            // out entirely. The arena slot carries STORAGE_BUFFER_BIT by
            // construction; the instance buffer is created
            // ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY|TRANSFER_DST and
            // does NOT, so the two sides take different addressFlags
            // (VUID-13122 / VUID-13123).
            VulkanAddressCommands::CmdCopyRange(cmd, staged.Gpu, VulkanAddressCommands::StorageUsage::Present,
                                                instanceBuffer.Address,
                                                VulkanAddressCommands::StorageUsage::Absent,
                                                packed.size() * sizeof(VkAccelerationStructureInstanceKHR));

            VkBufferMemoryBarrier2 uploadBarrier{};
            uploadBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
            uploadBarrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
            uploadBarrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            uploadBarrier.dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
            // SHADER_READ, not ACCELERATION_STRUCTURE_READ. The two are not
            // interchangeable and the difference is exactly here:
            // ACCELERATION_STRUCTURE_READ covers reading an acceleration
            // STRUCTURE, while a build's read of its INPUT data — instances,
            // vertices, indices, transforms — is a shader read. Naming the
            // wrong one leaves a real read-after-write hazard on the instance
            // buffer that sync validation catches and nothing else would:
            // "vkCmdBuildAccelerationStructuresKHR reads instance data ...
            // which was previously written by vkCmdCopyBuffer".
            uploadBarrier.dstAccessMask =
                VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
            uploadBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            uploadBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            uploadBarrier.buffer = instanceBuffer.Buffer;
            uploadBarrier.offset = 0;
            uploadBarrier.size = VK_WHOLE_SIZE;
            VkDependencyInfo dep{};
            dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
            dep.bufferMemoryBarrierCount = 1;
            dep.pBufferMemoryBarriers = &uploadBarrier;
            vkCmdPipelineBarrier2(cmd, &dep);
        }

        const u32 packedCount = static_cast<u32>(packed.size());

        VkAccelerationStructureGeometryKHR geometry{};
        geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        geometry.flags = 0;
        geometry.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
        geometry.geometry.instances.arrayOfPointers = VK_FALSE;
        geometry.geometry.instances.data.deviceAddress = instanceBuffer.Address;

        VkAccelerationStructureBuildGeometryInfoKHR build{};
        build.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
        build.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        // ALWAYS a full build, never VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE,
        // and so never ALLOW_UPDATE either. A request to refit is recorded as a
        // build into the SAME storage and reported as InPlaceRebuild.
        //
        // An in-place update of the TLAS (src == dst) read past the end of the
        // structure's storage on an RTX 4090 with Drift's eight instances: a
        // device fault, "READ of invalid address", one page after the storage.
        // It is silent wherever the next page is mapped, which is almost
        // everywhere in a shared memory block, and that is how it lived here
        // unseen; it took the structure landing in the last 4 KiB of a block.
        // With the TLAS storage in a dedicated allocation, so that nothing
        // follows it, the update faulted in every run and a full build into the
        // same storage ran clean for thousands of frames. The update also
        // faulted with async compute off, so it is not a reader on the other
        // queue. The call matched the size query in flags, geometry and
        // primitive count, and master's Drift scene refitted six to thirteen
        // instances without a fault, so what in that instance set triggers the
        // over-read is not known. A TLAS build is cheap at these counts and is
        // what the vendors recommend over a refit in any case.
        // docs/agent-rules/vulkan-tlas-is-rebuilt-not-refitted.md has the runs.
        build.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        build.geometryCount = 1;
        build.pGeometries = &geometry;
        build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;

        VkAccelerationStructureBuildSizesInfoKHR sizes{};
        sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
        vkGetAccelerationStructureBuildSizesKHR(device->GetDevice(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                                &build, &packedCount, &sizes);

        // The storage was sized for the count it was built with, so ANY change
        // in instance count takes a new structure — shrinking as much as
        // growing. `packed` can be shorter than `instances` (an instance whose
        // BLAS is not built yet is skipped above), which is why this compares
        // what is actually about to be built.
        if (used == TlasBuildReason::Update && packedCount != m_TlasBuiltPrimitiveCount)
        {
            used = packedCount > m_TlasBuiltPrimitiveCount ? TlasBuildReason::InstanceCountGrew
                                                           : TlasBuildReason::InstanceCountShrank;
        }

        if (used != TlasBuildReason::Update || m_Tlas == VK_NULL_HANDLE ||
            sizes.accelerationStructureSize > m_TlasStorage.Size)
        {
            DeviceBuffer storage{};
            if (!CreateDeviceBuffer(*device, sizes.accelerationStructureSize,
                                    VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR,
                                    kAccelerationStructureAlignment, "RayTracing/TLAS", storage))
            {
                return { used, false };
            }
            VkAccelerationStructureCreateInfoKHR createInfo{};
            createInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
            createInfo.buffer = storage.Buffer;
            createInfo.offset = 0;
            createInfo.size = sizes.accelerationStructureSize;
            createInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
            VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
            if (const VkResult created = vkCreateAccelerationStructureKHR(device->GetDevice(), &createInfo, nullptr, &handle);
                created != VK_SUCCESS)
            {
                // Once per run of failures; the scene withholds the address for all of it.
                if (!m_TlasCreationFailureReported)
                {
                    OLO_CORE_ERROR("[RayTracing/Vulkan] TLAS creation failed (VkResult {}, {} bytes)", static_cast<int>(created),
                                   sizes.accelerationStructureSize);
                    m_TlasCreationFailureReported = true;
                }
                RetireDeviceBuffer(storage);
                return { used, false };
            }
            if (m_Tlas != VK_NULL_HANDLE)
            {
                VulkanDeferredReclaim::Get().Enqueue(m_Tlas);
                RetireDeviceBuffer(m_TlasStorage);
            }
            m_Tlas = handle;
            m_TlasStorage = storage;
            m_TlasCapacity = packedCount;
            if (used == TlasBuildReason::Update)
            {
                used = TlasBuildReason::InstanceCountGrew;
            }

            VkAccelerationStructureDeviceAddressInfoKHR addressInfo{};
            addressInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
            addressInfo.accelerationStructure = handle;
            m_TlasAddress = vkGetAccelerationStructureDeviceAddressKHR(device->GetDevice(), &addressInfo);
        }

        // What is left as Update kept its storage: the same instances, the
        // same structure, rebuilt from this frame's transforms.
        if (used == TlasBuildReason::Update)
        {
            used = TlasBuildReason::InPlaceRebuild;
        }
        build.dstAccelerationStructure = m_Tlas;

        const VkDeviceSize scratchNeeded = sizes.buildScratchSize;
        if (!EnsureScratch(scratchNeeded))
        {
            return { used, false };
        }
        build.scratchData.deviceAddress = m_Scratch.Address;

        // The BLAS builds recorded earlier this frame must complete before the
        // TLAS build reads their structures.
        VkMemoryBarrier2 barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        barrier.srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        barrier.dstAccessMask =
            VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        VkDependencyInfo dep{};
        dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        dep.memoryBarrierCount = 1;
        dep.pMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(cmd, &dep);

        VkAccelerationStructureBuildRangeInfoKHR range{};
        range.primitiveCount = packedCount;
        const VkAccelerationStructureBuildRangeInfoKHR* rangePtr = &range;
        vkCmdBuildAccelerationStructuresKHR(cmd, 1, &build, &rangePtr);
        m_BuildsPendingBarrier = true;
        m_TlasBuiltPrimitiveCount = packedCount;
        m_TlasCurrent = true;
        m_TlasCreationFailureReported = false;
        return { used, true };
    }

    u64 VulkanRayTracingBackend::GetTlasDeviceAddress() const
    {
        return m_Tlas != VK_NULL_HANDLE && m_TlasCurrent ? static_cast<u64>(m_TlasAddress) : 0u;
    }

    void VulkanRayTracingBackend::RecordBuildToReadBarrier()
    {
        if (!m_Capabilities.Supported || !m_BuildsPendingBarrier)
        {
            return;
        }
        const VkCommandBuffer cmd = AcquireCommandBuffer();
        if (cmd == VK_NULL_HANDLE)
        {
            return;
        }
        // The Vulkan spec models acceleration-structure synchronisation with
        // ordinary memory barriers — there is no per-AS barrier object — so
        // this is a global VkMemoryBarrier2 rather than a buffer barrier over
        // the storage. The destination scope names every shader stage a ray
        // query can run in.
        VkMemoryBarrier2 barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        barrier.srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                               VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
        VkDependencyInfo dep{};
        dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        dep.memoryBarrierCount = 1;
        dep.pMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(cmd, &dep);
        m_BuildsPendingBarrier = false;
    }

    void VulkanRayTracingBackend::RecordDeformToBuildBarrier()
    {
        if (!m_Capabilities.Supported)
        {
            return;
        }
        const VkCommandBuffer cmd = AcquireCommandBuffer();
        if (cmd == VK_NULL_HANDLE)
        {
            return;
        }
        // Issue #1229's producer hazard: SkeletalDeformPass wrote an animated
        // surface's vertices with a compute dispatch, and RecordBlasBuilds on
        // the next node reads those exact bytes.
        //
        // The destination ACCESS is SHADER_READ, not ACCELERATION_STRUCTURE_
        // READ, and the distinction is the one worth getting right. A build
        // reads its INPUT geometry as shader storage; ACCELERATION_STRUCTURE_
        // READ describes reading an acceleration structure, which a BLAS build
        // does not do to its vertex stream. The instance-buffer barrier above
        // makes the same distinction for the same reason.
        //
        // A global VkMemoryBarrier2 rather than one buffer barrier per surface:
        // a crowd is hundreds of small buffers, the whole set is written and
        // then the whole set is read, and hundreds of buffer barriers cost more
        // than the one global the driver collapses them into anyway.
        //
        // Emitted unconditionally rather than behind a pending-write flag, and
        // that asymmetry with RecordBuildToReadBarrier is deliberate: the
        // caller only reaches this after a dispatch it actually recorded, so
        // there is no "nothing happened" case for a flag to suppress, and a
        // flag that could go stale between two nodes is a worse failure than a
        // redundant barrier.
        VkMemoryBarrier2 barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        barrier.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                               VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        // The build reads it as shader storage; the hit shaders read the very
        // same bytes by device address later in the frame, which is why the
        // destination scope covers them too rather than relying on the
        // build->read barrier to cover a write it never saw.
        barrier.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT;
        VkDependencyInfo dep{};
        dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        dep.memoryBarrierCount = 1;
        dep.pMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(cmd, &dep);
    }

    void VulkanRayTracingBackend::PublishStats(SceneStats& stats) const
    {
        u64 asBytes = m_TlasStorage.Size;
        for (const DeviceBuffer& instances : m_TlasInstances)
        {
            asBytes += instances.Size;
        }
        // Derived from the RESIDENT entries every time (#1342). This used to be a running
        // sum incremented at each compaction and never decremented, so a BLAS retired,
        // rebuilt or destroyed kept its saving on the books: the "currently resident"
        // figure the stats document only ever grew.
        u64 compactionSaved = 0;
        for (const auto& [key, entry] : m_Blas)
        {
            asBytes += entry.Storage.Size;
            if (entry.CompactionState == BlasEntry::Compaction::Compacted && entry.BuiltSize > entry.CompactedSize)
                compactionSaved += entry.BuiltSize - entry.CompactedSize;
        }
        stats.Resident.AccelerationStructureBytes = asBytes;
        stats.Resident.ScratchBytes = m_Scratch.Size;
        stats.Resident.CompactionSavedBytes = compactionSaved;
        stats.Frame.BlasCompactions = m_FrameCompactions;
        stats.Frame.BlasBuilds = m_FrameBlasBuilds;
        stats.Frame.BlasRefits = m_FrameBlasRefits;
        // Additive: RayTracingScene already counts the instances it could
        // not offer at all, and these are the ones it offered that the
        // backend then could not trace.
        stats.Frame.InstancesSkipped += m_FrameInstancesSkipped;
    }

    void VulkanRayTracingBackend::RetireWorld()
    {
        for (auto& [key, entry] : m_Blas)
        {
            DestroyBlasEntry(entry);
        }
        m_Blas.clear();
        m_RecordedBuildKeys.clear();
        if (m_Tlas != VK_NULL_HANDLE)
        {
            VulkanDeferredReclaim::Get().Enqueue(m_Tlas);
            m_Tlas = VK_NULL_HANDLE;
        }
        RetireDeviceBuffer(m_TlasStorage);
        for (DeviceBuffer& instances : m_TlasInstances)
        {
            RetireDeviceBuffer(instances);
        }
        RetireDeviceBuffer(m_Scratch);
        m_TlasAddress = 0;
        m_TlasCapacity = 0;
        m_TlasBuiltPrimitiveCount = 0;
        m_TlasCurrent = false;
        m_BuildsPendingBarrier = false;
        m_FrameCompactions = 0;
        m_FrameBlasBuilds = 0;
        m_FrameBlasRefits = 0;
        m_FrameInstancesSkipped = 0;
    }

    void VulkanRayTracingBackend::Shutdown()
    {
        RetireWorld();
        {
            std::scoped_lock lock(m_SizeCacheMutex);
            m_SizeCache.clear();
        }
        if (m_CompactionQueryPool != VK_NULL_HANDLE)
        {
            VulkanDeferredReclaim::Get().Enqueue(m_CompactionQueryPool);
            m_CompactionQueryPool = VK_NULL_HANDLE;
        }
        m_QuerySlotOwner.clear();
        m_FreeQuerySlots.clear();
    }

    std::unique_ptr<IRayTracingBackend> CreateVulkanRayTracingBackend()
    {
        return std::make_unique<VulkanRayTracingBackend>();
    }
} // namespace OloEngine::RayTracing

#endif // OLO_WITH_VULKAN
