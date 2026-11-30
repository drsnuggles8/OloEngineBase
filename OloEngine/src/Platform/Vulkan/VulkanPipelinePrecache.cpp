#include "OloEnginePCH.h"

#if OLO_WITH_VULKAN

#include "Platform/Vulkan/VulkanPipelinePrecache.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Renderer/RHI/RHIResourceRegistry.h"
#include "Platform/Vulkan/VulkanBufferResources.h"
#include "Platform/Vulkan/VulkanComputeShader.h"
#include "Platform/Vulkan/VulkanDevice.h"
#include "Platform/Vulkan/VulkanFramebuffer.h"
#include "Platform/Vulkan/VulkanImageInfoRegistry.h"
#include "Platform/Vulkan/VulkanShader.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <fstream>
#include <sstream>

namespace OloEngine
{
    namespace
    {
        [[nodiscard]] VulkanRenderTargetDesc ToTargets(const PipelineSignature& signature)
        {
            VulkanRenderTargetDesc targets;
            targets.ColorCount = std::min(signature.ColorCount, PipelineSignature::kMaxColorAttachments);
            for (u32 i = 0; i < targets.ColorCount; ++i)
            {
                targets.ColorFormats[i] = static_cast<VkFormat>(signature.ColorFormats[i]);
            }
            targets.DepthFormat = static_cast<VkFormat>(signature.DepthFormat);
            targets.Samples = signature.Samples;
            return targets;
        }

        [[nodiscard]] VulkanRenderTargetDesc ToTargets(const VulkanPipelineBuilder::Key& key)
        {
            VulkanRenderTargetDesc targets;
            targets.ColorCount = std::min(key.ColorCount, 8u);
            targets.ColorFormats = key.ColorFormats;
            targets.DepthFormat = key.DepthFormat;
            targets.Samples = key.Samples;
            return targets;
        }

        [[nodiscard]] u32 GraphicsStageMask(const VulkanShader& shader)
        {
            u32 mask = 0;
            for (const VkShaderStageFlagBits stage :
                 { VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
                   VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, VK_SHADER_STAGE_TASK_BIT_EXT,
                   VK_SHADER_STAGE_MESH_BIT_EXT })
            {
                if (shader.GetModule(stage) != VK_NULL_HANDLE)
                {
                    mask |= static_cast<u32>(stage);
                }
            }
            return mask;
        }

        [[nodiscard]] std::optional<std::string> ReadFile(const std::filesystem::path& path)
        {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(path, ec))
            {
                return std::nullopt;
            }
            std::ifstream in(path, std::ios::binary);
            if (!in)
            {
                return std::nullopt;
            }
            std::ostringstream text;
            text << in.rdbuf();
            return text.str();
        }

        enum class ManifestSource : u8
        {
            Shipped, ///< Checked in or staged by Build Game: a broken one is our bug.
            Machine, ///< This machine's record: a crash mid-write is the user's weather.
        };

        // A missing file is normal (first launch, or a build with no seed); an
        // unreadable or malformed one is logged and ignored — the manifest is
        // an optimisation, and a broken one must cost a cold start, never a
        // failed launch. A SHIPPED manifest that does not parse whole is an
        // error, not a warning (#1650): Build Game wrote it, so a broken one is
        // our tooling's fault, and losing it silently would cost every first
        // launch its lead time with nothing but a warning line.
        void LoadInto(PipelineManifest& manifest, const std::filesystem::path& path, const ManifestSource source)
        {
            const char* what = source == ManifestSource::Shipped ? "shipped manifest" : "manifest";
            const auto text = ReadFile(path);
            if (!text.has_value())
            {
                return;
            }
            std::string error;
            sizet rejected = 0;
            auto parsed = PipelineManifest::Parse(*text, &error, &rejected);
            if (!parsed.has_value())
            {
                if (source == ManifestSource::Shipped)
                {
                    OLO_CORE_ERROR("[Vulkan/PSO] {} {} ignored: {}. Build Game stages it; build the package again",
                                   what, path.string(), error);
                }
                else
                {
                    OLO_CORE_WARN("[Vulkan/PSO] {} {} ignored: {}", what, path.string(), error);
                }
                return;
            }
            const std::string dropped =
                rejected > 0 ? std::format(", {} invalid entr{} dropped", rejected, rejected == 1 ? "y" : "ies")
                             : std::string{};
            if (rejected > 0 && source == ManifestSource::Shipped)
            {
                OLO_CORE_ERROR("[Vulkan/PSO] {} {}: {} pipeline key(s){}. Build Game stages it; build the package "
                               "again",
                               what, path.string(), parsed->GetEntryCount(), dropped);
            }
            else
            {
                OLO_CORE_INFO("[Vulkan/PSO] {} {}: {} pipeline key(s){}", what, path.string(),
                              parsed->GetEntryCount(), dropped);
            }
            manifest.Merge(*parsed);
        }
    } // namespace

    VulkanPipelinePrecache& VulkanPipelinePrecache::Get()
    {
        static auto* s_Instance = new VulkanPipelinePrecache(); // deliberately leaked, like the builder
        return *s_Instance;
    }

    void VulkanPipelinePrecache::Start(const StartOptions& options)
    {
        {
            std::lock_guard lock(m_Mutex);
            if (m_Started)
            {
                return;
            }
            m_Persist = options.LoadAndSaveManifest;
            if (m_Persist)
            {
                // The manifest Build Game staged beside a package's assets.
                // The editor, run from OloEditor/, has no file there.
                LoadInto(m_Manifest, std::filesystem::path(PipelineManifest::kPackagedSeedPath), ManifestSource::Shipped);
                LoadInto(m_Manifest, PipelineManifest::MachineFilePath(), ManifestSource::Machine);
            }
            m_Manifest.BeginSession();
            ResetSelectionLocked();
            {
                std::lock_guard recordLock(m_RecordMutex);
                m_Recording = true;
            }
            m_JobsPerFrame = static_cast<u32>(
                std::clamp<i64>(Levers::VulkanPsoPrecacheJobsPerFrame().value_or(kDefaultJobsPerFrame), 1, 1024));
            // Support is a fact about the device, and a new Start can be a new device.
            m_SignatureSupport.clear();
            m_UnsupportedSignatures = 0;
            m_Started = true;
            // Shaders built before the device's precache started (boot shaders)
            // are requested now.
            RequestAllLocked();
        }

        if (options.StartWorkers)
        {
            const u32 workers = static_cast<u32>(
                std::clamp<i64>(Levers::VulkanPsoPrecacheWorkers().value_or(kDefaultWorkers), 1, kMaxWorkers));
            std::lock_guard workLock(m_WorkMutex);
            m_StopRequested = false;
            m_Tokens = 0;
            m_LastFrameTick = std::chrono::steady_clock::now();
            m_LastGrant = m_LastFrameTick;
            for (u32 i = 0; i < workers; ++i)
            {
                m_Workers[i] = std::thread([this]
                                           { WorkerLoop(); });
            }
            m_WorkerCount = workers;
        }
        OLO_CORE_INFO("[Vulkan/PSO] precache started: {} manifest key(s), {} job(s)/frame, {} worker(s){}",
                      m_Manifest.GetEntryCount(), m_JobsPerFrame, m_WorkerCount,
                      Levers::VulkanPsoPrecache() == Levers::Tristate::Off ? " — REQUESTS OFF (OLO_VK_PSO_PRECACHE=0)"
                                                                           : "");
    }

    void VulkanPipelinePrecache::ResetSelectionLocked()
    {
        // A session starts with no configuration: nothing published before
        // it (or after a previous Stop) describes what this one draws.
        // Until a tag is published the configuration is the empty tag (a
        // session that draws only 2D never publishes one).
        m_SelectedTags.Empty();
        m_SelectedTags.Add(FString());
        m_PublishedTag = {};
        m_FrameTags.Empty();
        m_LastFrameTags.Empty();
        m_PublishFrame = 0;
        m_TagLastSeen.clear();
        // What the previous session's render pipelines declared and what
        // content it submitted describe that session: a new one is told again
        // (every frame publishes, and the epoch makes content note itself
        // again), exactly as a new process would be.
        m_DeclaredSources.clear();
        m_Content.clear();
        ++m_DeclarationGeneration;
        m_ContentEpoch.fetch_add(1, std::memory_order_relaxed);
        for (auto& [shader, tracked] : m_Graphics)
        {
            tracked.DeclaredKeys.Empty();
            tracked.LaneKeysReadyGeneration = 0;
        }
        std::lock_guard recordLock(m_RecordMutex);
        m_RecordTag = {};
        m_PendingRecords.Empty();
    }

    void VulkanPipelinePrecache::StopWorkers()
    {
        {
            std::lock_guard workLock(m_WorkMutex);
            m_StopRequested = true;
        }
        m_WorkCv.notify_all();
        for (u32 i = 0; i < m_WorkerCount; ++i)
        {
            if (m_Workers[i].joinable())
            {
                m_Workers[i].join();
            }
        }
        m_WorkerCount = 0;
    }

    void VulkanPipelinePrecache::Stop()
    {
        StopWorkers();
        std::lock_guard lock(m_Mutex);
        if (!m_Started)
        {
            return;
        }
        SaveManifestLocked();
        m_Started = false;
        ResetSelectionLocked();
        m_SelectedTags.Empty(); // stopped: not even the start-up placeholder is selected
        std::lock_guard recordLock(m_RecordMutex);
        m_Recording = false;
    }

    void VulkanPipelinePrecache::SaveManifest()
    {
        std::lock_guard lock(m_Mutex);
        SaveManifestLocked();
    }

    void VulkanPipelinePrecache::SaveManifestLocked()
    {
        DrainPendingRecordsLocked();
        if (!m_Started || !m_Persist || !m_Manifest.IsDirty())
        {
            return;
        }
        m_Manifest.Trim();
        const auto path = PipelineManifest::MachineFilePath();
        // Atomic (temporary + rename): another editor sharing the cache root
        // may be reading it, and Build Game copies it straight into a package.
        AtomicWriteOptions options;
        options.CreateParentDirectories = true;
        if (!FileSystem::WriteFileAtomically(path, m_Manifest.Serialize(), options))
        {
            OLO_CORE_WARN("[Vulkan/PSO] could not write {} — the next session starts without it", path.string());
            return;
        }
        m_Manifest.ClearDirty();
        OLO_CORE_INFO("[Vulkan/PSO] manifest saved: {} pipeline key(s) to {}", m_Manifest.GetEntryCount(),
                      path.string());
    }

    bool VulkanPipelinePrecache::IsStarted() const
    {
        std::lock_guard lock(m_Mutex);
        return m_Started;
    }

    // -------------------------------------------------------------------------
    // Content
    // -------------------------------------------------------------------------

    void VulkanPipelinePrecache::RequestFromManifest(Tracked& tracked, VulkanShader* graphics,
                                                     VulkanComputeShader* compute)
    {
        tracked.SelectedKeys.Empty();
        tracked.HasSelectedEntries = false;
        if (!m_Started || Levers::VulkanPsoPrecache() == Levers::Tristate::Off)
        {
            return;
        }
        // Keys recorded since the last Tick count too.
        DrainPendingRecordsLocked();
        auto& builder = VulkanPipelineBuilder::Get();
        if (compute != nullptr)
        {
            // A compute pipeline's key is the shader and its layout, nothing
            // else: there are no targets to learn from a draw or a declaration,
            // so it is requested the moment the shader exists (#1669), with or
            // without a manifest entry.
            if (const auto key = builder.RequestCompute(tracked.ShaderKey, compute->GetModule(),
                                                        compute->GetRootDataLayout(), tracked.Name.ToView(),
                                                        PipelineRequestPriority::Selected);
                key.has_value())
            {
                tracked.SelectedKeys.Add(*key);
                tracked.HasSelectedEntries = true;
            }
            m_ReadinessDirty = true;
            return;
        }
        // EntriesFor's pointers stay valid while m_Mutex is held: only Record
        // (also under m_Mutex) grows the manifest.
        // Selected-configuration entries first, the others speculatively after.
        TArray<const PipelineManifestEntry*> entries =
            m_Manifest.EntriesFor(tracked.Name.ToView(), tracked.StageMask, std::string_view{});
        const auto isSelected = [this](const PipelineManifestEntry* entry)
        {
            return m_SelectedTags.ContainsByPredicate([entry](const FString& tag)
                                                      { return entry->SeenUnder(tag.ToView()); });
        };
        std::ranges::stable_partition(entries, isSelected);
        for (const PipelineManifestEntry* entry : entries)
        {
            const bool selected = isSelected(entry);
            const auto priority = selected ? PipelineRequestPriority::Selected : PipelineRequestPriority::Speculative;
            std::optional<VulkanPipelineBuilder::Key> key;
            if (graphics != nullptr)
            {
                if (!IsSupportedOnDeviceLocked(entry->Signature))
                {
                    continue;
                }
                key = builder.RequestGraphics(*graphics, ToTargets(entry->Signature),
                                              entry->Signature.PatchControlPoints, priority);
            }
            if (selected && key.has_value() && !tracked.SelectedKeys.Contains(*key))
            {
                tracked.SelectedKeys.Add(*key);
                tracked.HasSelectedEntries = true;
            }
        }
        m_ReadinessDirty = true;
    }

    bool VulkanPipelinePrecache::IsSupportedOnDeviceLocked(const PipelineSignature& signature)
    {
        auto* device = VulkanDevice::Get();
        if (device == nullptr)
        {
            return true; // no device: the builder refuses the request itself
        }
        std::string id = std::format("{}:{}:{}:", signature.DepthFormat, signature.Samples, signature.PatchControlPoints);
        for (u32 i = 0; i < signature.ColorCount; ++i)
        {
            id += std::format("{},", signature.ColorFormats[i]);
        }
        if (const auto it = m_SignatureSupport.find(id); it != m_SignatureSupport.end())
        {
            return it->second;
        }

        const VkPhysicalDevice physical = device->GetPhysicalDevice();
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(physical, &properties);
        const VkPhysicalDeviceLimits& limits = properties.limits;
        const auto hasFeature = [physical](const u32 format, const VkFormatFeatureFlags feature)
        {
            VkFormatProperties formatProperties{};
            vkGetPhysicalDeviceFormatProperties(physical, static_cast<VkFormat>(format), &formatProperties);
            return (formatProperties.optimalTilingFeatures & feature) == feature;
        };
        const auto sampleBit = static_cast<VkSampleCountFlags>(signature.Samples);

        std::string reason;
        bool anyAttachment = false;
        if (signature.ColorCount > limits.maxColorAttachments)
        {
            reason = std::format("{} colour attachments, the device allows {}", signature.ColorCount,
                                 limits.maxColorAttachments);
        }
        for (u32 i = 0; i < signature.ColorCount && reason.empty(); ++i)
        {
            const u32 format = signature.ColorFormats[i];
            if (format == VK_FORMAT_UNDEFINED)
            {
                continue; // an unused location under dynamic rendering
            }
            anyAttachment = true;
            if (!hasFeature(format, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT))
            {
                reason = std::format("colour format {} is not a colour attachment on this device", format);
            }
            else if ((limits.framebufferColorSampleCounts & sampleBit) == 0)
            {
                reason = std::format("{} samples exceed framebufferColorSampleCounts {:#x}", signature.Samples,
                                     limits.framebufferColorSampleCounts);
            }
        }
        if (reason.empty() && signature.DepthFormat != VK_FORMAT_UNDEFINED)
        {
            anyAttachment = true;
            if (!hasFeature(signature.DepthFormat, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))
            {
                reason = std::format("depth format {} is not a depth attachment on this device", signature.DepthFormat);
            }
            else if ((limits.framebufferDepthSampleCounts & sampleBit) == 0)
            {
                reason = std::format("{} samples exceed framebufferDepthSampleCounts {:#x}", signature.Samples,
                                     limits.framebufferDepthSampleCounts);
            }
        }
        if (reason.empty() && !anyAttachment && (limits.framebufferNoAttachmentsSampleCounts & sampleBit) == 0)
        {
            reason = std::format("{} samples exceed framebufferNoAttachmentsSampleCounts {:#x}", signature.Samples,
                                 limits.framebufferNoAttachmentsSampleCounts);
        }
        if (reason.empty() && signature.PatchControlPoints > limits.maxTessellationPatchSize)
        {
            reason = std::format("patch size {} exceeds maxTessellationPatchSize {}", signature.PatchControlPoints,
                                 limits.maxTessellationPatchSize);
        }

        const bool supported = reason.empty();
        m_SignatureSupport.emplace(std::move(id), supported);
        if (!supported)
        {
            ++m_UnsupportedSignatures;
            OLO_CORE_WARN("[Vulkan/PSO] a manifest signature is not requested on this device: {} (recorded on "
                          "another GPU, or from a packaged seed)",
                          reason);
        }
        return supported;
    }

    void VulkanPipelinePrecache::RequestAllLocked()
    {
        for (auto& [shader, tracked] : m_Graphics)
        {
            RequestFromManifest(tracked, const_cast<VulkanShader*>(shader), nullptr);
        }
        for (auto& [shader, tracked] : m_Compute)
        {
            RequestFromManifest(tracked, nullptr, const_cast<VulkanComputeShader*>(shader));
        }
        RequestAllDeclarationsLocked();
    }

    void VulkanPipelinePrecache::OnShaderReady(VulkanShader& shader)
    {
        if (shader.GetCompilationStatus() != ShaderCompilationStatus::Ready)
        {
            return;
        }
        std::lock_guard lock(m_Mutex);
        Tracked& tracked = m_Graphics[&shader];
        tracked.Name = FString(shader.GetName());
        tracked.StageMask = GraphicsStageMask(shader);
        tracked.ShaderKey = shader.GetPipelineIndexKey();
        tracked.Compute = false;
        tracked.DeclaredReady = false;
        RequestFromManifest(tracked, &shader, nullptr);
        // A shader built after its pass declared it (a lazy load, a material's
        // custom shader compiled later) is requested against those targets now.
        ++m_DeclarationGeneration;
        RequestFromDeclarations(tracked, shader);
    }

    void VulkanPipelinePrecache::OnShaderReloaded(VulkanShader& shader,
                                                  const TArray<VulkanPipelineBuilder::Key>& invalidated)
    {
        std::lock_guard lock(m_Mutex);
        Tracked& tracked = m_Graphics[&shader];
        tracked.Name = FString(shader.GetName());
        tracked.StageMask = GraphicsStageMask(shader); // an edit can change the stage set
        tracked.ShaderKey = shader.GetPipelineIndexKey();
        tracked.Compute = false;
        tracked.DeclaredReady = false; // InvalidateShader cleared the ledger's claim with the entries
        RequestFromManifest(tracked, &shader, nullptr);
        // The declared keys first, so the rebuilt pipelines stay DECLARED in
        // the ledger (the re-requests of the invalidated keys below are then
        // duplicates of these where a pass declares them).
        ++m_DeclarationGeneration;
        RequestFromDeclarations(tracked, shader);
        if (!m_Started || Levers::VulkanPsoPrecache() == Levers::Tristate::Off)
        {
            return;
        }
        // Every pipeline the old modules had: the same targets, requested again
        // against the rebuilt shader (its layout may have changed, so the key is
        // re-derived, never reused). These were in use, so they go first.
        for (const VulkanPipelineBuilder::Key& old : invalidated)
        {
            if (const auto key = VulkanPipelineBuilder::Get().RequestGraphics(shader, ToTargets(old), old.PatchControlPoints);
                key.has_value() && !tracked.SelectedKeys.Contains(*key))
            {
                tracked.SelectedKeys.Add(*key);
                tracked.HasSelectedEntries = true;
            }
        }
        m_ReadinessDirty = true;
    }

    void VulkanPipelinePrecache::OnShaderDestroyed(const VulkanShader& shader)
    {
        std::lock_guard lock(m_Mutex);
        m_Graphics.erase(&shader);
        // Its address can be the next shader's: forget what content said about it.
        m_Content.erase(&shader);
        ++m_DeclarationGeneration;
        m_ReadinessDirty = true;
    }

    // -------------------------------------------------------------------------
    // Pass declarations (issue #1669)
    // -------------------------------------------------------------------------

    std::optional<VulkanRenderTargetDesc>
    VulkanPipelinePrecache::ResolveTargetsLocked(const DrawTargetSignature& signature,
                                                 const VkFormat backbufferFormat) const
    {
        VulkanRenderTargetDesc targets;
        if (signature.Backbuffer)
        {
            // Exactly what EnsureRenderingScopeForDraw records for the
            // swapchain image: one colour attachment, no depth, one sample.
            if (backbufferFormat == VK_FORMAT_UNDEFINED)
            {
                return std::nullopt;
            }
            targets.ColorCount = 1;
            targets.ColorFormats[0] = backbufferFormat;
            targets.Samples = 1;
            return targets;
        }
        targets.Samples = std::max(signature.Samples, 1u);
        targets.ColorCount = std::min(signature.ColorCount, DrawTargetSignature::kMaxColorAttachments);
        // The format of a texture named by handle, as the draw path reads it
        // from the live image; VK_FORMAT_UNDEFINED when the texture is not live.
        const auto formatOfTexture = [](const RHI::ResourceHandle texture) -> VkFormat
        {
            const u64 native = RHI::ResourceRegistry::Get().ResolveNativeForBackend(texture);
            if (native == 0)
            {
                return VK_FORMAT_UNDEFINED;
            }
            const auto* info = VulkanImageInfoRegistry::Get().Lookup(reinterpret_cast<VkImage>(native));
            return info != nullptr ? info->Format : VK_FORMAT_UNDEFINED;
        };
        for (u32 i = 0; i < targets.ColorCount; ++i)
        {
            if (signature.ColorTextures[i].IsValid())
            {
                // A texture attached by handle to a raw framebuffer.
                targets.ColorFormats[i] = formatOfTexture(signature.ColorTextures[i]);
                if (targets.ColorFormats[i] == VK_FORMAT_UNDEFINED)
                {
                    return std::nullopt;
                }
                continue;
            }
            // None is a location with no attachment: VK_FORMAT_UNDEFINED, as
            // the draw path records a null image slot.
            targets.ColorFormats[i] = VulkanFramebuffer::AttachmentVkFormat(signature.ColorFormats[i]);
        }
        if (signature.DepthTexture.IsValid())
        {
            // A layer of a texture the framebuffer does not own: the draw path
            // reads the format from that image (AttachDepthTextureArrayLayer).
            targets.DepthFormat = formatOfTexture(signature.DepthTexture);
            if (targets.DepthFormat == VK_FORMAT_UNDEFINED)
            {
                return std::nullopt;
            }
        }
        else
        {
            targets.DepthFormat = VulkanFramebuffer::AttachmentVkFormat(signature.DepthFormat);
        }
        return targets;
    }

    VulkanShader* VulkanPipelinePrecache::FindTrackedShaderLocked(const RHI::ResourceHandle shader) const
    {
        if (!shader.IsValid())
        {
            return nullptr;
        }
        const auto* entry = VulkanRootObjectRegistry::Get().Lookup(shader);
        if (entry == nullptr || entry->Kind != VulkanRootObjectKind::Shader)
        {
            return nullptr;
        }
        auto* candidate = static_cast<VulkanShader*>(entry->Object);
        return m_Graphics.contains(candidate) ? candidate : nullptr;
    }

    void VulkanPipelinePrecache::RequestFromDeclarations(Tracked& tracked, VulkanShader& shader)
    {
        tracked.DeclaredKeys.Empty();
        tracked.LaneKeysReadyGeneration = 0;
        if (!m_Started || Levers::VulkanPsoPrecache() == Levers::Tristate::Off || m_DeclaredSources.empty())
        {
            return;
        }
        const auto contentIt = m_Content.find(&shader);
        const ContentShader* content = contentIt != m_Content.end() ? &contentIt->second : nullptr;
        const Shader* identity = &shader;
        auto& builder = VulkanPipelineBuilder::Get();
        const auto requestInto = [&](const DrawTargetSignature& signature, const VkFormat backbufferFormat,
                                     const u32 patchControlPoints, const PipelineRequestPriority priority,
                                     const DrawContentKind kind, const bool fromLane)
        {
            const auto targets = ResolveTargetsLocked(signature, backbufferFormat);
            if (!targets.has_value())
            {
                return;
            }
            const auto key = builder.RequestGraphics(shader, *targets, patchControlPoints, priority,
                                                     PipelineRequestOrigin::Declaration);
            if (!key.has_value())
            {
                return;
            }
            // Two passes (or two views) can declare the same key.
            if (DeclaredKey* existing = tracked.DeclaredKeys.FindByPredicate([&key](const DeclaredKey& declared)
                                                                             { return declared.PipelineKey == *key; });
                existing != nullptr)
            {
                existing->Content = existing->Content | kind;
                existing->FromLane = existing->FromLane || fromLane;
                return;
            }
            tracked.DeclaredKeys.Add({ *key, kind, fromLane });
        };
        const auto request = [&](const DrawTargetSignature& signature, const u32 patchControlPoints,
                                 const PipelineRequestPriority priority, const DrawContentKind kind, const bool fromLane)
        {
            if (!signature.Backbuffer)
            {
                requestInto(signature, VK_FORMAT_UNDEFINED, patchControlPoints, priority, kind, fromLane);
                return;
            }
            // A draw into "the backbuffer" is drawn into whichever image a
            // frame hands the API as one: every format seen so far.
            for (u32 i = 0; i < m_BackbufferFormatCount; ++i)
            {
                requestInto(signature, m_BackbufferFormats[i], patchControlPoints, priority, kind, fromLane);
            }
        };
        for (const auto& [source, declared] : m_DeclaredSources)
        {
            for (const DeclaredDraw& draw : declared.Draws)
            {
                if (draw.Program != nullptr)
                {
                    if (draw.Program == identity)
                    {
                        request(draw.Targets, draw.PatchControlPoints, PipelineRequestPriority::Selected, draw.Content,
                                /*fromLane=*/false);
                    }
                }
                else if (content != nullptr && HasAnyLane(content->Lanes, draw.Lane))
                {
                    // Content submitted this shader to the lane: its draw is in
                    // the frame being built, so it goes ahead of the queue.
                    request(draw.Targets, content->PatchControlPoints, PipelineRequestPriority::Urgent,
                            DrawContentKind::None, /*fromLane=*/true);
                }
            }
        }
        m_ReadinessDirty = true;
    }

    void VulkanPipelinePrecache::RequestAllDeclarationsLocked()
    {
        for (auto& [shader, tracked] : m_Graphics)
        {
            RequestFromDeclarations(tracked, *const_cast<VulkanShader*>(shader));
        }
        if (m_Started && !m_DeclaredSources.empty() && Levers::VulkanPsoPrecache() != Levers::Tristate::Off)
        {
            // From here on a draw inside a pass is judged against what the
            // passes declared. Not with the precache lever off: nothing is
            // requested then (the A/B arm of pso-precache-readiness.md rule
            // 10), so "no declaration requested this key" would be true of
            // every draw and say nothing about the pass.
            VulkanPipelineBuilder::Get().NoteDeclarationsPublished();
        }
        m_ReadinessDirty = true;
    }

    void VulkanPipelinePrecache::PublishDeclaredDraws(const u64 source,
                                                      const std::span<const PipelineDrawDeclaration> draws, const u64 hash)
    {
        std::lock_guard lock(m_Mutex);
        if (!m_Started)
        {
            return;
        }
        DeclaredSource& declared = m_DeclaredSources[source];
        if (declared.Hash == hash && declared.Draws.Num() == static_cast<i32>(draws.size()))
        {
            // The steady state: nothing new to request. Unless some draws
            // could not name their targets when they were published (a texture
            // attached by handle whose image did not exist yet): those are
            // looked at again now and then, and requested once they resolve.
            if (declared.Unresolved == 0 || ++declared.PublishesSinceRetry < kUnresolvedRetryPublishes)
            {
                return;
            }
            declared.PublishesSinceRetry = 0;
            const u32 unresolved = CountUnresolvedLocked(declared);
            if (unresolved == declared.Unresolved)
            {
                return;
            }
            declared.Unresolved = unresolved;
            ++m_DeclarationGeneration;
            RequestAllDeclarationsLocked();
            return;
        }
        declared.Draws.Empty();
        declared.Draws.Reserve(static_cast<i32>(draws.size()));
        for (const PipelineDrawDeclaration& draw : draws)
        {
            declared.Draws.Add({ draw.Program.Raw(), draw.Lane, draw.Content, draw.Targets, draw.PatchControlPoints });
        }
        declared.Hash = hash;
        declared.PublishesSinceRetry = 0;
        declared.Unresolved = CountUnresolvedLocked(declared);
        if (declared.Unresolved > 0)
        {
            // Not silent: these draws are declared and request nothing until
            // their textures exist, so their first use may still be a counted
            // creation. Logged per changed set, never per frame.
            OLO_CORE_WARN("[Vulkan/PSO] {} of {} declared draw(s) name a texture by handle that is not live yet; they "
                          "are requested once it is (checked again every {} frames)",
                          declared.Unresolved, declared.Draws.Num(), kUnresolvedRetryPublishes);
        }
        ++m_DeclarationGeneration;
        RequestAllDeclarationsLocked();
    }

    u32 VulkanPipelinePrecache::CountUnresolvedLocked(const DeclaredSource& declared) const
    {
        u32 unresolved = 0;
        for (const DeclaredDraw& draw : declared.Draws)
        {
            // The backbuffer is not a handle: its formats arrive through
            // SetBackbufferFormat, which requests again by itself.
            if (draw.Targets.Backbuffer)
            {
                continue;
            }
            const bool byHandle = draw.Targets.DepthTexture.IsValid() ||
                                  std::ranges::any_of(draw.Targets.ColorTextures, [](const RHI::ResourceHandle texture)
                                                      { return texture.IsValid(); });
            if (byHandle && !ResolveTargetsLocked(draw.Targets, VK_FORMAT_UNDEFINED).has_value())
            {
                ++unresolved;
            }
        }
        return unresolved;
    }

    void VulkanPipelinePrecache::RetireDeclaredDraws(const u64 source)
    {
        std::lock_guard lock(m_Mutex);
        if (m_DeclaredSources.erase(source) == 0)
        {
            return;
        }
        ++m_DeclarationGeneration;
        RequestAllDeclarationsLocked();
    }

    void VulkanPipelinePrecache::NoteContentShader(const DrawContentLane lanes, const RHI::ResourceHandle shader,
                                                   const u32 patchControlPoints)
    {
        if (lanes == DrawContentLane::None || !shader.IsValid())
        {
            return;
        }
        std::lock_guard lock(m_Mutex);
        if (!m_Started)
        {
            return;
        }
        const auto* entry = VulkanRootObjectRegistry::Get().Lookup(shader);
        if (entry == nullptr || entry->Kind != VulkanRootObjectKind::Shader)
        {
            return;
        }
        auto* vulkanShader = static_cast<VulkanShader*>(entry->Object);
        ContentShader& content = m_Content[vulkanShader];
        const DrawContentLane merged = content.Lanes | lanes;
        const u32 patch = patchControlPoints != 0 ? patchControlPoints : content.PatchControlPoints;
        if (merged == content.Lanes && patch == content.PatchControlPoints)
        {
            return;
        }
        content.Lanes = merged;
        content.PatchControlPoints = patch;
        ++m_DeclarationGeneration;
        // A shader not tracked yet (still compiling) is requested when
        // OnShaderReady tracks it: the note above is what that reads.
        if (const auto it = m_Graphics.find(vulkanShader); it != m_Graphics.end())
        {
            RequestFromDeclarations(it->second, *vulkanShader);
        }
    }

    template<typename Filter>
    PipelineContentState VulkanPipelinePrecache::StateOfDeclaredKeysLocked(const Tracked& tracked, Filter&& filter,
                                                                           bool& any) const
    {
        const auto& builder = VulkanPipelineBuilder::Get();
        for (const DeclaredKey& declared : tracked.DeclaredKeys)
        {
            if (!filter(declared))
            {
                continue;
            }
            any = true;
            // A failed or invalidated key is not "compiling": nothing is
            // working on it, and its draw retries synchronously (counted).
            // Holding content back for it would hold it back for ever.
            const auto state = builder.GetRequestState(declared.PipelineKey);
            if (state == VulkanPipelineBuilder::RequestState::Queued ||
                state == VulkanPipelineBuilder::RequestState::InFlight)
            {
                return PipelineContentState::Compiling;
            }
        }
        return PipelineContentState::Ready;
    }

    PipelineContentState VulkanPipelinePrecache::GetContentState(const RHI::ResourceHandle shader)
    {
        std::lock_guard lock(m_Mutex);
        if (!m_Started || Levers::VulkanPsoPrecache() == Levers::Tristate::Off)
        {
            return PipelineContentState::Unknown; // nothing is requested: every draw creates its own
        }
        VulkanShader* vulkanShader = FindTrackedShaderLocked(shader);
        if (vulkanShader == nullptr)
        {
            return PipelineContentState::Unknown;
        }
        Tracked& tracked = m_Graphics.find(vulkanShader)->second;
        if (tracked.LaneKeysReadyGeneration == m_DeclarationGeneration)
        {
            return PipelineContentState::Ready;
        }
        bool any = false;
        const PipelineContentState state = StateOfDeclaredKeysLocked(
            tracked, [](const DeclaredKey& declared)
            { return declared.FromLane; },
            any);
        if (!any)
        {
            return PipelineContentState::Unknown;
        }
        if (state == PipelineContentState::Ready)
        {
            tracked.LaneKeysReadyGeneration = m_DeclarationGeneration;
        }
        return state;
    }

    PipelineContentState VulkanPipelinePrecache::GetDeclaredContentState(const DrawContentKind kinds)
    {
        std::lock_guard lock(m_Mutex);
        const sizet index = std::to_underlying(kinds) & 3u;
        if (!m_Started || index == 0 || Levers::VulkanPsoPrecache() == Levers::Tristate::Off)
        {
            return PipelineContentState::Ready;
        }
        const u64 completions = VulkanPipelineBuilder::Get().GetCompletions();
        KindState& cached = m_KindStates[index];
        // A created pipeline stays created within a generation, so Ready needs
        // no second look; Compiling is asked again once something finished.
        if (cached.Generation == m_DeclarationGeneration &&
            (cached.State == PipelineContentState::Ready || cached.Completions == completions))
        {
            return cached.State;
        }
        PipelineContentState state = PipelineContentState::Ready;
        for (const auto& [shader, tracked] : m_Graphics)
        {
            bool any = false;
            if (StateOfDeclaredKeysLocked(
                    tracked, [kinds](const DeclaredKey& declared)
                    { return HasAnyKind(declared.Content, kinds); },
                    any) == PipelineContentState::Compiling)
            {
                state = PipelineContentState::Compiling;
                break;
            }
        }
        cached = { m_DeclarationGeneration, completions, state };
        return state;
    }

    void VulkanPipelinePrecache::SetBackbufferFormat(const VkFormat format)
    {
        if (format == VK_FORMAT_UNDEFINED)
        {
            return;
        }
        std::lock_guard lock(m_Mutex);
        // Called for every backbuffer a frame sets (two per frame under HDR
        // output), so a known format must cost one short scan and nothing
        // else: re-requesting on every change of the LAST format re-requested
        // every declaration twice a frame.
        for (u32 i = 0; i < m_BackbufferFormatCount; ++i)
        {
            if (m_BackbufferFormats[i] == format)
            {
                return;
            }
        }
        if (m_BackbufferFormatCount == kMaxBackbufferFormats)
        {
            return; // more formats than any session has; its draws create synchronously, counted
        }
        m_BackbufferFormats[m_BackbufferFormatCount++] = format;
        ++m_DeclarationGeneration;
        if (m_Started)
        {
            RequestAllDeclarationsLocked();
        }
    }

    void VulkanPipelinePrecache::OnComputeShaderReady(VulkanComputeShader& shader)
    {
        if (!shader.IsValid())
        {
            return;
        }
        std::lock_guard lock(m_Mutex);
        Tracked& tracked = m_Compute[&shader];
        tracked.Name = FString(shader.GetName());
        tracked.StageMask = static_cast<u32>(VK_SHADER_STAGE_COMPUTE_BIT);
        tracked.ShaderKey = shader.GetPipelineIndexKey();
        tracked.Compute = true;
        tracked.DeclaredReady = false;
        RequestFromManifest(tracked, nullptr, &shader);
    }

    void VulkanPipelinePrecache::OnComputeShaderReloaded(VulkanComputeShader& shader,
                                                         const TArray<VulkanPipelineBuilder::Key>& invalidated)
    {
        std::lock_guard lock(m_Mutex);
        Tracked& tracked = m_Compute[&shader];
        tracked.Name = FString(shader.GetName());
        tracked.StageMask = static_cast<u32>(VK_SHADER_STAGE_COMPUTE_BIT);
        tracked.ShaderKey = shader.GetPipelineIndexKey();
        tracked.Compute = true;
        tracked.DeclaredReady = false;
        RequestFromManifest(tracked, nullptr, &shader);
        if (!m_Started || Levers::VulkanPsoPrecache() == Levers::Tristate::Off || invalidated.IsEmpty())
        {
            return;
        }
        // A compute shader has one key per layout; the rebuilt one is requested.
        if (const auto key = VulkanPipelineBuilder::Get().RequestCompute(tracked.ShaderKey, shader.GetModule(),
                                                                         shader.GetRootDataLayout(),
                                                                         tracked.Name.ToView());
            key.has_value() && !tracked.SelectedKeys.Contains(*key))
        {
            tracked.SelectedKeys.Add(*key);
            tracked.HasSelectedEntries = true;
        }
        m_ReadinessDirty = true;
    }

    void VulkanPipelinePrecache::OnComputeShaderDestroyed(const VulkanComputeShader& shader)
    {
        std::lock_guard lock(m_Mutex);
        m_Compute.erase(&shader);
        m_ReadinessDirty = true;
    }

    // -------------------------------------------------------------------------
    // Configuration, recording, per-frame work
    // -------------------------------------------------------------------------

    void VulkanPipelinePrecache::SetConfigurationTag(const std::string_view tag)
    {
        std::lock_guard lock(m_Mutex);
        if (!m_Started)
        {
            return;
        }
        if (m_PublishedTag.ToView() != tag)
        {
            m_PublishedTag = FString(tag);
            std::lock_guard recordLock(m_RecordMutex);
            m_RecordTag = m_PublishedTag;
        }
        if (!m_FrameTags.ContainsByPredicate([tag](const FString& t)
                                             { return t.ToView() == tag; }))
        {
            m_FrameTags.Add(FString(tag));
        }
        // The session's first configuration needs no window: there is no
        // previous selection to protect, and the boot requests are waiting.
        // (Only while the empty tag is the start-up placeholder, never once it
        // has been drawn: then it is a configuration like any other.)
        const bool emptyTagDrawn = m_FrameTags.ContainsByPredicate([](const FString& t)
                                                                   { return t.IsEmpty(); });
        const bool nothingSelected = m_TagLastSeen.empty() && !emptyTagDrawn && m_SelectedTags.Num() == 1 &&
                                     m_SelectedTags[0].IsEmpty();
        if (nothingSelected && !tag.empty())
        {
            TArray<FString> first;
            first.Add(FString(tag));
            ApplySelectedTagsLocked(std::move(first));
            return;
        }
        // A readiness claim is a claim about the SELECTED configurations. A
        // draw under another one starts now, before the next Tick selects it,
        // and must not be judged against the old claim: withdraw it at once
        // (ClaimsAllowedLocked makes none until the drawn tags are selected).
        if (!IsSelectedLocked(tag))
        {
            RevokeReadyClaimsLocked();
        }
    }

    bool VulkanPipelinePrecache::IsSelectedLocked(const std::string_view tag) const
    {
        return m_SelectedTags.ContainsByPredicate([tag](const FString& t)
                                                  { return t.ToView() == tag; });
    }

    bool VulkanPipelinePrecache::ClaimsAllowedLocked() const
    {
        // Every configuration drawn in the last publishing frame and so far in
        // this one must be selected; with nothing published (a 2D-only
        // session) the last published tag (the empty one) is the configuration.
        if (m_LastFrameTags.IsEmpty() && m_FrameTags.IsEmpty())
        {
            return IsSelectedLocked(m_PublishedTag.ToView());
        }
        const auto selected = [this](const FString& tag)
        { return IsSelectedLocked(tag.ToView()); };
        return std::ranges::all_of(m_LastFrameTags, selected) && std::ranges::all_of(m_FrameTags, selected);
    }

    FString VulkanPipelinePrecache::JoinSelectedTagsLocked() const
    {
        FString joined;
        for (const FString& tag : m_SelectedTags)
        {
            if (!joined.IsEmpty())
            {
                joined += " + ";
            }
            joined += tag;
        }
        return joined;
    }

    void VulkanPipelinePrecache::ApplySelectedTagsLocked(TArray<FString> tags)
    {
        const bool added = tags.ContainsByPredicate([this](const FString& tag)
                                                    { return !IsSelectedLocked(tag.ToView()); });
        m_SelectedTags = std::move(tags);
        if (added)
        {
            // A configuration joined: its entries are requested at the front of
            // the queue, readiness is judged against the larger set, and every
            // pipeline's next draw records under the new tag.
            RevokeReadyClaimsLocked();
            VulkanPipelineBuilder::Get().BeginRecordingEpoch();
        }
        // Recompute each shader's selected keys (a shrink only drops keys, so
        // an existing claim stays valid; the requests are duplicates).
        RequestAllLocked();
        m_ReadinessDirty = true;
    }

    void VulkanPipelinePrecache::RevokeReadyClaimsLocked()
    {
        for (auto& [shader, tracked] : m_Graphics)
        {
            if (tracked.DeclaredReady)
            {
                VulkanPipelineBuilder::Get().DeclareShaderReady(tracked.ShaderKey, false);
                tracked.DeclaredReady = false;
            }
        }
        for (auto& [shader, tracked] : m_Compute)
        {
            if (tracked.DeclaredReady)
            {
                VulkanPipelineBuilder::Get().DeclareShaderReady(tracked.ShaderKey, false);
                tracked.DeclaredReady = false;
            }
        }
        m_ReadinessDirty = true;
    }

    std::string VulkanPipelinePrecache::GetConfigurationTag() const
    {
        std::lock_guard lock(m_Mutex);
        return JoinSelectedTagsLocked().ToStdString();
    }

    void VulkanPipelinePrecache::RecordDrawCreation(const std::string_view shader, const u32 stageMask,
                                                    const PipelineSignature& signature)
    {
        std::lock_guard recordLock(m_RecordMutex);
        if (m_Recording)
        {
            m_PendingRecords.Add({ FString(shader), stageMask, signature, m_RecordTag });
        }
    }

    void VulkanPipelinePrecache::DrainPendingRecordsLocked()
    {
        TArray<VulkanPipelinePrecacheRecord> pending;
        {
            std::lock_guard recordLock(m_RecordMutex);
            if (m_PendingRecords.IsEmpty())
            {
                return;
            }
            pending = std::move(m_PendingRecords);
            m_PendingRecords.Empty();
        }
        for (const VulkanPipelinePrecacheRecord& record : pending)
        {
            (void)m_Manifest.Record(record.Shader.ToView(), record.StageMask, record.Signature, record.Tag.ToView());
        }
    }

    void VulkanPipelinePrecache::Tick()
    {
        {
            std::lock_guard lock(m_Mutex);
            if (!m_Started)
            {
                return;
            }
            DrainPendingRecordsLocked();
            // The selection window (see SetConfigurationTag). A frame that
            // published nothing (no frame graph compiled) changes nothing.
            if (!m_FrameTags.IsEmpty())
            {
                ++m_PublishFrame;
                const auto byName = [](const FString& x, const FString& y)
                { return x.ToView() < y.ToView(); };
                const auto sameTags = [](const TArray<FString>& x, const TArray<FString>& y)
                {
                    return std::ranges::equal(x, y, [](const FString& l, const FString& r)
                                              { return l.ToView() == r.ToView(); });
                };
                bool windowChanged = false;
                for (const FString& tag : m_FrameTags)
                {
                    const bool inserted = m_TagLastSeen.insert_or_assign(tag.ToStdString(), m_PublishFrame).second;
                    windowChanged = windowChanged || inserted;
                }
                std::ranges::sort(m_FrameTags, byName);
                if (!sameTags(m_FrameTags, m_LastFrameTags))
                {
                    m_ReadinessDirty = true;
                }
                m_LastFrameTags = std::move(m_FrameTags);
                m_FrameTags.Empty();

                windowChanged = std::erase_if(m_TagLastSeen, [this](const auto& item)
                                              { return m_PublishFrame - item.second >= kTagWindowFrames; }) > 0 ||
                                windowChanged;
                // Steady state (the same tags every frame) rebuilds nothing.
                if (windowChanged)
                {
                    TArray<FString> window;
                    for (const auto& [tag, seen] : m_TagLastSeen)
                    {
                        window.Add(FString(tag));
                    }
                    std::ranges::sort(window, byName);
                    if (!sameTags(window, m_SelectedTags))
                    {
                        ApplySelectedTagsLocked(std::move(window));
                    }
                }
            }
            EvaluateReadinessLocked(/*force=*/false);
        }
        // This frame's budget. Not accumulated: an idle frame does not buy a
        // larger burst later, so the per-frame cost stays bounded.
        {
            std::lock_guard workLock(m_WorkMutex);
            m_Tokens = (m_WorkerCount > 0 && !m_HoldWorkers) ? m_JobsPerFrame : 0u;
            m_LastFrameTick = std::chrono::steady_clock::now();
            m_LastGrant = m_LastFrameTick;
        }
        m_WorkCv.notify_all();
    }

    void VulkanPipelinePrecache::WorkerLoop()
    {
        for (;;)
        {
            {
                std::unique_lock workLock(m_WorkMutex);
                while (!m_StopRequested && m_Tokens == 0)
                {
                    m_WorkCv.wait_for(workLock, kLoadingRefillInterval);
                    // No frame for a while: the process is loading (a packaged
                    // runtime compiles shaders and loads its scene for tens of
                    // seconds before its first frame). Refill at the per-frame
                    // rate, so requests made during loading are prepared on
                    // these threads instead of all landing on the first frame;
                    // nothing waits for them, so loading gains no stall. While
                    // frames are coming, even slow ones, only Tick grants.
                    const auto now = std::chrono::steady_clock::now();
                    if (m_Tokens == 0 && !m_HoldWorkers && now - m_LastFrameTick >= kNoFrameThreshold &&
                        now - m_LastGrant >= kLoadingRefillInterval)
                    {
                        m_Tokens = m_JobsPerFrame;
                        m_LastGrant = now;
                    }
                }
                if (m_StopRequested)
                {
                    return;
                }
                --m_Tokens;
            }
            if (!VulkanPipelineBuilder::Get().PrepareNextQueued())
            {
                // Nothing queued: give the rest of this frame's budget back and
                // sleep until the next Tick.
                std::lock_guard workLock(m_WorkMutex);
                m_Tokens = 0;
            }
        }
    }

    void VulkanPipelinePrecache::HoldWorkersForTesting(const bool hold)
    {
        {
            std::lock_guard workLock(m_WorkMutex);
            m_HoldWorkers = hold;
            if (hold)
            {
                m_Tokens = 0;
            }
        }
        m_WorkCv.notify_all();
    }

    sizet VulkanPipelinePrecache::PrepareQueued(const sizet maxJobs)
    {
        sizet ran = 0;
        while (ran < maxJobs && VulkanPipelineBuilder::Get().PrepareNextQueued())
        {
            ++ran;
        }
        return ran;
    }

    // -------------------------------------------------------------------------
    // Readiness
    // -------------------------------------------------------------------------

    void VulkanPipelinePrecache::EvaluateReadinessLocked(const bool force)
    {
        auto& builder = VulkanPipelineBuilder::Get();
        const u64 completions = builder.GetCompletions();
        if (!force && !m_ReadinessDirty && completions == m_EvaluatedCompletions)
        {
            return;
        }
        m_EvaluatedCompletions = completions;
        m_ReadinessDirty = false;

        // Claims are made only while every configuration drawn is a selected
        // one; during a switch, before the new set settles, nothing is ready.
        const bool claimsAllowed = ClaimsAllowedLocked();

        PipelineReadinessSnapshot& r = m_LastReadiness;
        r.TrackedShaders = 0;
        r.ReadyShaders = 0;
        r.UnknownShaders = 0;
        r.PendingShaders.Empty();
        bool allReady = true;
        const auto evaluate = [&](Tracked& tracked)
        {
            ++r.TrackedShaders;
            if (!tracked.HasSelectedEntries && tracked.DeclaredKeys.IsEmpty())
            {
                // No claim: no pass declares this shader, and the manifest has
                // never seen it drawn under the selected configuration (a claim
                // made before the selection shrank past its last entry is
                // withdrawn here).
                if (tracked.DeclaredReady)
                {
                    builder.DeclareShaderReady(tracked.ShaderKey, false);
                    tracked.DeclaredReady = false;
                }
                ++r.UnknownShaders;
                return;
            }
            u32 prepared = 0;
            u32 failed = 0;
            const auto count = [&](const VulkanPipelineBuilder::Key& key)
            {
                const auto state = builder.GetRequestState(key);
                prepared += state == VulkanPipelineBuilder::RequestState::Ready ? 1u : 0u;
                failed += state == VulkanPipelineBuilder::RequestState::Failed ? 1u : 0u;
            };
            for (const VulkanPipelineBuilder::Key& key : tracked.SelectedKeys)
            {
                count(key);
            }
            // The declared keys are the selected configuration by definition:
            // they are what the passes draw now. A key in both lists is
            // counted on both sides of the comparison.
            for (const DeclaredKey& declared : tracked.DeclaredKeys)
            {
                count(declared.PipelineKey);
            }
            const u32 requested = static_cast<u32>(tracked.SelectedKeys.Num() + tracked.DeclaredKeys.Num());
            const bool ready = claimsAllowed && prepared == requested;
            if (ready != tracked.DeclaredReady)
            {
                builder.DeclareShaderReady(tracked.ShaderKey, ready);
                tracked.DeclaredReady = ready;
            }
            if (ready)
            {
                ++r.ReadyShaders;
                return;
            }
            allReady = false;
            if (r.PendingShaders.Num() < static_cast<i32>(kMaxPendingShadersReported))
            {
                r.PendingShaders.Add({ tracked.Name, requested, prepared, failed });
            }
        };
        for (auto& [shader, tracked] : m_Graphics)
        {
            evaluate(tracked);
        }
        for (auto& [shader, tracked] : m_Compute)
        {
            evaluate(tracked);
        }
        r.RenderReady = allReady && r.ReadyShaders > 0;
    }

    void VulkanPipelinePrecache::FillSnapshot(PipelineReadinessSnapshot& snapshot)
    {
        const auto stats = VulkanPipelineBuilder::Get().GetRequestStats();
        std::lock_guard lock(m_Mutex);
        DrainPendingRecordsLocked();
        EvaluateReadinessLocked(/*force=*/true);
        snapshot.Model = PipelineReadinessModel::VulkanPipelineObjects;
        snapshot.Pipelines = stats.Counters;
        snapshot.PrecacheEnabled = m_Started && Levers::VulkanPsoPrecache() != Levers::Tristate::Off;
        snapshot.ConfigurationTag = JoinSelectedTagsLocked();
        snapshot.JobsPerFrame = m_WorkerCount > 0 ? m_JobsPerFrame : 0u;
        snapshot.Queued = stats.Queued;
        snapshot.InFlight = stats.InFlight;
        snapshot.CachedPipelines = stats.CachedPipelines;
        snapshot.ManifestEntries = m_Manifest.GetEntryCount();
        snapshot.TrackedShaders = m_LastReadiness.TrackedShaders;
        snapshot.ReadyShaders = m_LastReadiness.ReadyShaders;
        snapshot.UnknownShaders = m_LastReadiness.UnknownShaders;
        snapshot.UnsupportedSignatures = m_UnsupportedSignatures;
        snapshot.RenderReady = m_LastReadiness.RenderReady && stats.Queued == 0 && stats.InFlight == 0;
        snapshot.PendingShaders = m_LastReadiness.PendingShaders;
        snapshot.DeclaredDraws = 0;
        snapshot.DeclaredLaneTargets = 0;
        for (const auto& [source, declared] : m_DeclaredSources)
        {
            snapshot.DeclaredDraws += static_cast<u32>(declared.Draws.Num());
            for (const DeclaredDraw& draw : declared.Draws)
            {
                snapshot.DeclaredLaneTargets += draw.Program != nullptr ? 0u : 1u;
            }
        }
        snapshot.ContentShaders = static_cast<u32>(m_Content.size());
        // What the live passes and the noted content are waiting for, without
        // what only the manifest asked for (#1886): the scene pipeline gate
        // must not hold a load until a whole manifest has compiled. A compute
        // pipeline has no targets, so every live compute shader's is requested
        // when the shader exists and counts here too.
        snapshot.DeclaredPending = 0;
        const auto& builder = VulkanPipelineBuilder::Get();
        for (const auto& [shader, tracked] : m_Graphics)
        {
            for (const DeclaredKey& declared : tracked.DeclaredKeys)
            {
                const auto state = builder.GetRequestState(declared.PipelineKey);
                if (state == VulkanPipelineBuilder::RequestState::Queued ||
                    state == VulkanPipelineBuilder::RequestState::InFlight)
                {
                    ++snapshot.DeclaredPending;
                }
            }
        }
        for (const auto& [shader, tracked] : m_Compute)
        {
            for (const auto& key : tracked.SelectedKeys)
            {
                const auto state = builder.GetRequestState(key);
                if (state == VulkanPipelineBuilder::RequestState::Queued ||
                    state == VulkanPipelineBuilder::RequestState::InFlight)
                {
                    ++snapshot.DeclaredPending;
                }
            }
        }
        snapshot.UndeclaredDraws = VulkanPipelineBuilder::Get().GetUndeclaredDraws();
    }

    void VulkanPipelinePrecache::ResetCounters()
    {
        VulkanPipelineBuilder::Get().ResetRequestCounters();
    }

    PipelineManifest VulkanPipelinePrecache::CopyManifest()
    {
        std::lock_guard lock(m_Mutex);
        DrainPendingRecordsLocked();
        return m_Manifest;
    }

    void VulkanPipelinePrecache::SetManifestForTesting(PipelineManifest manifest)
    {
        std::lock_guard lock(m_Mutex);
        m_Manifest = std::move(manifest);
    }

    u64 VulkanPipelinePrecache::RestartColdForTesting(PipelineManifest manifest)
    {
        std::lock_guard lock(m_Mutex);
        m_Manifest = std::move(manifest);
        m_Manifest.BeginSession();
        // The configuration selection and the records still pending belong to
        // the session being thrown away, exactly as Start resets them.
        ResetSelectionLocked();
        // Every created pipeline, request and readiness claim goes: the next
        // draw of every key either finds the request this restart makes from
        // `manifest`, or is a never-requested miss, exactly as in a new process
        // with an empty pipeline cache. (Lock order: ours, then the builder's.)
        auto& builder = VulkanPipelineBuilder::Get();
        builder.ReleaseAll();
        builder.ResetRequestCounters();
        builder.BeginRecordingEpoch();
        for (auto& [shader, tracked] : m_Graphics)
        {
            tracked.DeclaredReady = false;
        }
        for (auto& [shader, tracked] : m_Compute)
        {
            tracked.DeclaredReady = false;
        }
        m_EvaluatedCompletions = ~0ull;
        RequestAllLocked();
        m_ReadinessDirty = true;
        return m_Manifest.GetSession();
    }
} // namespace OloEngine

#endif // OLO_WITH_VULKAN
