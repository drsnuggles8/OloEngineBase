#include "OloEnginePCH.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/StorageBufferRegistry.h"
#include "OloEngine/Renderer/Debug/RendererMemoryReport.h"
#include "OloEngine/Renderer/Renderer.h"
#include "Platform/OpenGL/OpenGLStorageBuffer.h"

#if OLO_WITH_VULKAN
// Sanctioned factory-include pattern (rhi-abstraction-boundary.md): this
// OLO_WITH_VULKAN-guarded factory TU may see Platform/Vulkan/ headers.
#include "Platform/Vulkan/VulkanTransientResources.h"
#endif

#include <atomic>
#include <exception>
#include <stdexcept>

namespace OloEngine
{
    namespace
    {
        std::atomic<u32> s_FailNextTryCreates{ 0 };

        // Every buffer passes through Create, so this is where the diagnostics
        // registry learns about it (StorageBufferRegistry.h), together with the
        // memory-owner scope the caller opened: a pooled buffer's binding is
        // nominal, and a reader must be able to tell.
        Ref<StorageBuffer> Registered(Ref<StorageBuffer> buffer, StorageBufferUsage usage)
        {
            if (buffer)
            {
                const RendererMemoryOwnerScope::Frame owner = RendererMemoryOwnerScope::Current();
                StorageBufferRegistry::Get().Register(buffer.Raw(), usage, FString(owner.Owner),
                                                      owner.Lifetime == MemoryLifetime::Pooled);
            }
            return buffer;
        }
    } // namespace

    StorageBuffer::~StorageBuffer()
    {
        StorageBufferRegistry::Get().Unregister(this);
    }

    Ref<StorageBuffer> StorageBuffer::Create(u32 size, u32 binding, StorageBufferUsage usage)
    {
        switch (Renderer::GetAPI())
        {
            case RendererAPI::API::None:
            {
                OLO_CORE_ASSERT(false, "RendererAPI::None is currently not supported!");
                return nullptr;
            }
            case RendererAPI::API::Vulkan:
            {
#if OLO_WITH_VULKAN
                // #691: the TransientPool's attribute-only path. A
                // Vulkan resource cannot exist without a device, so fall
                // through to the loud assert when none is up. Raw-new matches
                // this factory's OpenGL arm.
                if (VulkanDevice::Get() != nullptr)
                {
                    return Registered(Ref<StorageBuffer>(new VulkanStorageBuffer(size, binding, usage)), usage);
                }
#endif
                OLO_CORE_ASSERT(false, "RendererAPI::Vulkan: no VulkanDevice is up (or OLO_WITH_VULKAN is compiled out) — cannot create a Vulkan storage buffer!");
                return nullptr;
            }
            case RendererAPI::API::OpenGL:
            {
                return Registered(Ref<StorageBuffer>(new OpenGLStorageBuffer(size, binding, usage)), usage);
            }
        }

        OLO_CORE_ASSERT(false, "Unknown RendererAPI!");
        return nullptr;
    }

    Ref<StorageBuffer> StorageBuffer::TryCreate(u32 size, u32 binding, StorageBufferUsage usage)
    {
        try
        {
            if (u32 left = s_FailNextTryCreates.load(); left != 0u)
            {
                s_FailNextTryCreates.store(left - 1u);
                throw std::runtime_error("failed for a test");
            }
            Ref<StorageBuffer> buffer = Create(size, binding, usage);
            if (buffer && buffer->HasStorage())
                return buffer;
            OLO_CORE_ERROR("StorageBuffer: no memory for {} KiB", size >> 10u);
        }
        catch (const std::exception& e)
        {
            OLO_CORE_ERROR("StorageBuffer: no memory for {} KiB ({})", size >> 10u, e.what());
        }
        return nullptr;
    }

    void StorageBuffer::FailNextTryCreatesForTesting(u32 count)
    {
        s_FailNextTryCreates.store(count);
    }
} // namespace OloEngine
