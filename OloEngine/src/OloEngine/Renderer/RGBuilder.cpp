#include "OloEnginePCH.h"
#include "OloEngine/Renderer/RGBuilder.h"
#include "OloEngine/Renderer/RenderGraph.h"

#include <algorithm>
#include <string>
#include <unordered_set>

namespace OloEngine
{
    void RGBuilder::BeginPass(std::string_view passName)
    {
        m_CurrentPassName = passName;
        m_DeclaredReads.Reset();
        m_DeclaredWrites.Reset();
        m_DeclaredAccesses.Reset();
        m_DeclaredFeedbacks.Reset();
        m_DeclaredPassDependencies.Reset();
        m_DeclaredLifetimeExtensions.Reset();
        m_DeclaredOutOfBandAccesses.Reset();
        m_DeclaredDraws.Reset();
        m_NextVersionOrdinalByResource.clear();
    }

    std::optional<DrawTargetSignature> RGBuilder::DrawTargetsOf(const RGFramebufferHandle framebuffer)
    {
        if (!framebuffer.IsValid())
            return std::nullopt;
        if (const auto specification = m_Graph.DescribeFramebuffer(framebuffer); specification.has_value())
            return DrawTargetSignature::FromSpecification(*specification);
        // Not silent (#1669): a draw into this target stays undeclared, which
        // the backend counts at the draw; say here why. Once per pass and
        // resource: Setup() runs again on every compile. (Render thread only.)
        static std::unordered_set<std::string> s_Warned;
        const std::string resourceName{ m_Graph.GetResourceName(framebuffer).ToView() };
        if (s_Warned.insert(std::string(m_CurrentPassName.ToView()) + '\n' + resourceName).second)
        {
            OLO_CORE_WARN("RGBuilder::DrawTargetsOf: pass '{}' asked for the draw targets of framebuffer '{}', which "
                          "the graph cannot describe (no object and no descriptor formats). The draw is left "
                          "undeclared.",
                          m_CurrentPassName.ToView(), resourceName);
        }
        return std::nullopt;
    }

    namespace
    {
        // See SuppressDrawDeclarationsOfPassForTesting. Render thread only.
        std::string& SuppressedDeclarationPass()
        {
            static std::string s_Pass;
            return s_Pass;
        }
    } // namespace

    void RGBuilder::SuppressDrawDeclarationsOfPassForTesting(const std::string_view passNamePrefixes)
    {
        SuppressedDeclarationPass() = passNamePrefixes;
    }

    namespace
    {
        // Whether `passName` starts with one of the ';'-separated prefixes.
        [[nodiscard]] bool DeclarationsSuppressedFor(const std::string_view passName)
        {
            std::string_view rest = SuppressedDeclarationPass();
            while (!rest.empty())
            {
                const sizet end = rest.find(';');
                const std::string_view prefix = rest.substr(0, end);
                if (!prefix.empty() && passName.starts_with(prefix))
                    return true;
                if (end == std::string_view::npos)
                    break;
                rest.remove_prefix(end + 1);
            }
            return false;
        }
    } // namespace

    void RGBuilder::DeclareDraw(const DrawTargetSignature& targets, const Ref<Shader>& shader, const DrawOptions& options)
    {
        if (!shader)
            return;
        if (DeclarationsSuppressedFor(m_CurrentPassName.ToView()))
            return;
        PipelineDrawDeclaration draw;
        draw.Pass = m_CurrentPassName;
        draw.Program = shader;
        draw.Content = options.Content;
        draw.Targets = targets;
        draw.PatchControlPoints = options.PatchControlPoints;
        m_DeclaredDraws.Add(std::move(draw));
    }

    void RGBuilder::DeclareDraw(const RGFramebufferHandle target, const Ref<Shader>& shader, const DrawOptions& options)
    {
        if (!shader)
            return;
        if (const auto targets = DrawTargetsOf(target); targets.has_value())
            DeclareDraw(*targets, shader, options);
    }

    void RGBuilder::DeclareContentDraws(const DrawTargetSignature& targets, const DrawContentLane lanes)
    {
        if (lanes == DrawContentLane::None)
            return;
        if (DeclarationsSuppressedFor(m_CurrentPassName.ToView()))
            return;
        PipelineDrawDeclaration draw;
        draw.Pass = m_CurrentPassName;
        draw.Lane = lanes;
        draw.Targets = targets;
        m_DeclaredDraws.Add(std::move(draw));
    }

    void RGBuilder::DeclareContentDraws(const RGFramebufferHandle target, const DrawContentLane lanes)
    {
        if (const auto targets = DrawTargetsOf(target); targets.has_value())
            DeclareContentDraws(*targets, lanes);
    }

    void RGBuilder::ReadOutOfBand(std::string_view boundary, const RGOutOfBandEpoch epoch)
    {
        RecordOutOfBand(boundary, RGOutOfBandKind::GpuResource,
                        epoch == RGOutOfBandEpoch::PreviousFrame ? RGOutOfBandAccess::ReadPreviousFrame : RGOutOfBandAccess::Read);
    }

    void RGBuilder::WriteOutOfBand(std::string_view boundary)
    {
        RecordOutOfBand(boundary, RGOutOfBandKind::GpuResource, RGOutOfBandAccess::Write);
    }

    void RGBuilder::Publish(std::string_view publication)
    {
        RecordOutOfBand(publication, RGOutOfBandKind::CpuPublication, RGOutOfBandAccess::Write);
    }

    void RGBuilder::ConsumePublication(std::string_view publication)
    {
        RecordOutOfBand(publication, RGOutOfBandKind::CpuPublication, RGOutOfBandAccess::Read);
    }

    void RGBuilder::RecordOutOfBand(std::string_view boundary, const RGOutOfBandKind kind, const RGOutOfBandAccess access)
    {
        if (boundary.empty())
            return;

        // Negative control (#1331): drop this declaration as if the pass had
        // never made it. "Boundary" drops it for every pass, "Pass/Boundary"
        // for one. The access site still runs, so the ledger and the
        // reordering pair have something to catch.
        if (RGOutOfBand::IsDeclarationOmittedByFault(m_CurrentPassName.ToView(), boundary))
            return;

        if (std::ranges::any_of(m_DeclaredOutOfBandAccesses, [&](const RGOutOfBandDeclaration& declaration)
                                { return declaration.Boundary.ToView() == boundary && declaration.Access == access; }))
        {
            return;
        }

        m_DeclaredOutOfBandAccesses.Add(RGOutOfBandDeclaration{
            .Boundary = FString(boundary),
            .Kind = kind,
            .Access = access,
        });
    }

    std::string RGBuilder::BuildVersionedResourceName(std::string_view resourceName,
                                                      std::string_view versionTag)
    {
        auto stableTag = !versionTag.empty() ? std::string(versionTag) : m_CurrentPassName.ToStdString();
        if (stableTag.empty())
            stableTag = "Version";

        auto& nextOrdinal = m_NextVersionOrdinalByResource[std::string(resourceName)];
        ++nextOrdinal;

        auto derivedName = std::string(resourceName) + "@" + stableTag;
        if (nextOrdinal > 1u)
            derivedName += "_" + std::to_string(nextOrdinal);

        return derivedName;
    }

    void RGBuilder::RecordFeedback(std::string_view resourceName, const RGSubresourceRange& range,
                                   const std::optional<RGReadUsage> readUsage)
    {
        if (resourceName.empty())
            return;

        const auto sameRange = [&range](const RGFeedbackDeclaration& declaration)
        {
            return declaration.Range.BaseMip == range.BaseMip &&
                   declaration.Range.MipCount == range.MipCount &&
                   declaration.Range.BaseLayer == range.BaseLayer &&
                   declaration.Range.LayerCount == range.LayerCount &&
                   declaration.Range.BaseSlice == range.BaseSlice &&
                   declaration.Range.SliceCount == range.SliceCount;
        };

        if (const auto existingIt = std::ranges::find_if(m_DeclaredFeedbacks,
                                                         [resourceName, &sameRange, readUsage](const RGFeedbackDeclaration& declaration)
                                                         {
                                                             return declaration.ResourceName.ToView() == resourceName && declaration.ReadUsage == readUsage &&
                                                                    sameRange(declaration);
                                                         });
            existingIt != m_DeclaredFeedbacks.end())
        {
            return;
        }

        m_DeclaredFeedbacks.Add(RGFeedbackDeclaration{
            .ResourceName = resourceName,
            .Range = range,
            .ReadUsage = readUsage,
        });
    }

    void RGBuilder::DependsOnPass(std::string_view passName)
    {
        if (passName.empty())
            return;

        if (const auto alreadyDeclared = std::ranges::find_if(m_DeclaredPassDependencies, [&](const FString& name)
                                                              { return name.ToView() == passName; });
            alreadyDeclared == m_DeclaredPassDependencies.end())
        {
            m_DeclaredPassDependencies.Emplace(passName);
        }
    }

    void RGBuilder::DependsOnPreviousWriter(std::string_view resourceName)
    {
        if (resourceName.empty())
            return;

        const auto& previousWriter = m_Graph.GetLastWriterPassName(resourceName);
        if (previousWriter.IsEmpty() || previousWriter == m_CurrentPassName)
            return;

        DependsOnPass(previousWriter.ToView());
    }

    void RGBuilder::RecordRead(std::string_view resourceName, const RGReadUsage usage, const RGSubresourceRange& range)
    {
        // Defensive: validate the builder references are sane

        if (resourceName.empty())
            return;

        if (const auto alreadyDeclared = std::ranges::find_if(m_DeclaredReads, [&](const FString& name)
                                                              { return name.ToView() == resourceName; });
            alreadyDeclared == m_DeclaredReads.end())
            m_DeclaredReads.Emplace(resourceName);

        m_DeclaredAccesses.Add(RGAccessDeclaration{
            .ResourceName = resourceName,
            .IsWrite = false,
            .ReadUsage = usage,
            .WriteUsage = RGWriteUsage::RenderTarget,
            .Range = range,
        });
    }

    void RGBuilder::RecordWrite(std::string_view resourceName, const RGWriteUsage usage, const RGSubresourceRange& range)
    {
        // Defensive: validate the builder references are sane

        if (resourceName.empty())
            return;

        if (const auto alreadyDeclared = std::ranges::find_if(m_DeclaredWrites, [&](const FString& name)
                                                              { return name.ToView() == resourceName; });
            alreadyDeclared == m_DeclaredWrites.end())
            m_DeclaredWrites.Emplace(resourceName);

        m_DeclaredAccesses.Add(RGAccessDeclaration{
            .ResourceName = resourceName,
            .IsWrite = true,
            .ReadUsage = RGReadUsage::ShaderSample,
            .WriteUsage = usage,
            .Range = range,
        });
    }

    void RGBuilder::RecordLifetimeExtension(std::string_view resourceName)
    {
        if (resourceName.empty())
            return;

        if (const auto alreadyDeclared = std::ranges::find_if(m_DeclaredLifetimeExtensions, [&](const FString& name)
                                                              { return name.ToView() == resourceName; });
            alreadyDeclared == m_DeclaredLifetimeExtensions.end())
        {
            m_DeclaredLifetimeExtensions.Emplace(resourceName);
        }
    }

    // -------------------------------------------------------------------
    // Read operations
    // -------------------------------------------------------------------

    RGTextureHandle RGBuilder::ReadTransferSourceBeforeWrite(const RGTextureHandle handle)
    {
        const auto result = Read(handle, RGReadUsage::TransferSource);
        RecordFeedback(m_Graph.GetResourceName(handle).ToView(), RGSubresourceRange::Full(), RGReadUsage::TransferSource);
        return result;
    }

    RGTextureHandle RGBuilder::Read(
        RGTextureHandle handle,
        RGReadUsage usage,
        const RGSubresourceRange& range)
    {
        // Stub: record read declaration to graph for validation
        // and dependency tracking. For now, just return the handle;
        // full implementation will populate m_Graph's dependency DAG.
        OLO_CORE_ASSERT(handle.IsValid(), "Cannot read an invalid texture handle");

        if (const auto resourceName = m_Graph.GetResourceName(handle); resourceName.IsEmpty())
        {
            OLO_CORE_ERROR("RGBuilder::Read: pass='{}' texture handle (idx={}, gen={}) resolved to empty resource name — handle is stale or resource was never imported",
                           m_CurrentPassName.ToView(), handle.Index, handle.Generation);
        }
        else
        {
            RecordRead(resourceName.ToView(), usage, range);

            // Keep the parent storage alive without claiming a read of every
            // sibling attachment. Framebuffer writes expand to their views for
            // dependency tracking, including a synthetic parent dependency for
            // views created after their writer. The lifetime extension also
            // protects storage (as for Write(view)). A whole-FBO read here makes
            // a depth read conflict with an unrelated colour-attachment write.
            if (auto parent = m_Graph.FindAttachmentViewParent(resourceName.ToView());
                !parent.IsEmpty() && parent != resourceName)
            {
                RecordLifetimeExtension(parent.ToView());
            }
        }

        (void)usage;
        (void)range;
        return handle;
    }

    RGFramebufferHandle RGBuilder::Read(
        RGFramebufferHandle handle,
        RGReadUsage usage)
    {
        OLO_CORE_ASSERT(handle.IsValid(), "Cannot read an invalid framebuffer handle");

        if (const auto resourceName = m_Graph.GetResourceName(handle); resourceName.IsEmpty())
        {
            OLO_CORE_ERROR("RGBuilder::Read: pass='{}' framebuffer handle (idx={}, gen={}) resolved to empty resource name — handle is stale or resource was never imported",
                           m_CurrentPassName.ToView(), handle.Index, handle.Generation);
        }
        else
        {
            RecordRead(resourceName.ToView(), usage, RGSubresourceRange::Full());
        }

        (void)usage;
        return handle;
    }

    RGBufferHandle RGBuilder::Read(
        RGBufferHandle handle,
        RGReadUsage usage)
    {
        OLO_CORE_ASSERT(handle.IsValid(), "Cannot read an invalid buffer handle");

        if (const auto resourceName = m_Graph.GetResourceName(handle); resourceName.IsEmpty())
        {
            OLO_CORE_ERROR("RGBuilder::Read: pass='{}' buffer handle (idx={}, gen={}) resolved to empty resource name — handle is stale or resource was never imported",
                           m_CurrentPassName.ToView(), handle.Index, handle.Generation);
        }
        else
        {
            RecordRead(resourceName.ToView(), usage, RGSubresourceRange::Full());
        }

        (void)usage;
        return handle;
    }

    // -------------------------------------------------------------------
    // Write operations
    // -------------------------------------------------------------------

    void RGBuilder::Write(
        RGTextureHandle handle,
        RGWriteUsage usage,
        const RGSubresourceRange& range)
    {
        OLO_CORE_ASSERT(handle.IsValid(), "Cannot write an invalid texture handle");

        if (const auto resourceName = m_Graph.GetResourceName(handle); resourceName.IsEmpty())
        {
            OLO_CORE_ERROR("RGBuilder::Write: pass='{}' texture handle (idx={}, gen={}) resolved to empty resource name — handle is stale or resource was never imported",
                           m_CurrentPassName.ToView(), handle.Index, handle.Generation);
        }
        else
        {
            RecordWrite(resourceName.ToView(), usage, range);

            // When the write targets a framebuffer attachment view, also
            // extend the parent framebuffer's transient lifetime back to
            // this pass. Without this, a pass that seeds an MRT purely
            // through attachment-view writes (e.g. OITPreparePass writing
            // OITAccum/OITRevealage/OITDepthAttachment but never the parent
            // OITBuffer directly) doesn't count as a writer of the parent
            // framebuffer, so the transient planner's FirstPassIndex for the
            // parent starts at the first *reader* instead of this earlier
            // write — under-reporting the parent's lifetime and letting the
            // transient allocator alias its storage while the attachment is
            // still logically live.
            //
            // Reads and writes of attachment views retain their exact aspect
            // and index. Recording an access to the whole parent would expand
            // back onto every sibling and invent feedback on untouched images.
            // The lifetime extension protects storage without declaring those
            // extra accesses.
            if (auto parent = m_Graph.FindAttachmentViewParent(resourceName.ToView());
                !parent.IsEmpty() && parent != resourceName)
            {
                RecordLifetimeExtension(parent.ToView());
            }
        }

        (void)usage;
        (void)range;
        // Stub: record write for dependency tracking
    }

    void RGBuilder::Write(
        RGFramebufferHandle handle,
        RGWriteUsage usage)
    {
        OLO_CORE_ASSERT(handle.IsValid(), "Cannot write an invalid framebuffer handle");

        if (const auto resourceName = m_Graph.GetResourceName(handle); resourceName.IsEmpty())
        {
            OLO_CORE_ERROR("RGBuilder::Write: pass='{}' framebuffer handle (idx={}, gen={}) resolved to empty resource name — handle is stale or resource was never imported",
                           m_CurrentPassName.ToView(), handle.Index, handle.Generation);
        }
        else
        {
            RecordWrite(resourceName.ToView(), usage, RGSubresourceRange::Full());
        }

        (void)usage;
    }

    void RGBuilder::Write(
        RGBufferHandle handle,
        RGWriteUsage usage)
    {
        OLO_CORE_ASSERT(handle.IsValid(), "Cannot write an invalid buffer handle");

        if (const auto resourceName = m_Graph.GetResourceName(handle); resourceName.IsEmpty())
        {
            OLO_CORE_ERROR("RGBuilder::Write: pass='{}' buffer handle (idx={}, gen={}) resolved to empty resource name — handle is stale or resource was never imported",
                           m_CurrentPassName.ToView(), handle.Index, handle.Generation);
        }
        else
        {
            RecordWrite(resourceName.ToView(), usage, RGSubresourceRange::Full());
        }

        (void)usage;
    }

    RGTextureHandle RGBuilder::WriteNewVersion(
        const RGTextureHandle sourceHandle,
        const RGWriteUsage usage,
        std::string_view versionTag,
        const RGSubresourceRange& range)
    {
        OLO_CORE_ASSERT(sourceHandle.IsValid(), "Cannot create a new version from an invalid texture handle");

        const auto sourceResource = m_Graph.GetResourceName(sourceHandle);
        if (sourceResource.IsEmpty())
        {
            OLO_CORE_ERROR("RGBuilder::WriteNewVersion: pass='{}' texture handle (idx={}, gen={}) resolved to empty resource name — handle is stale or resource was never imported",
                           m_CurrentPassName.ToView(), sourceHandle.Index, sourceHandle.Generation);
            return {};
        }

        const auto versionedName = BuildVersionedResourceName(sourceResource.ToView(), versionTag);
        auto versionHandle = m_Graph.CreateVersionedTextureHandle(sourceHandle, versionedName, m_CurrentPassName.ToView());
        if (!versionHandle.IsValid())
        {
            OLO_CORE_ERROR("RGBuilder::WriteNewVersion: pass='{}' failed to create texture version '{}' from '{}'",
                           m_CurrentPassName.ToView(), versionedName, sourceResource.ToView());
            return {};
        }

        Write(versionHandle, usage, range);
        return versionHandle;
    }

    RGFramebufferHandle RGBuilder::WriteNewVersion(
        const RGFramebufferHandle sourceHandle,
        const RGWriteUsage usage,
        std::string_view versionTag)
    {
        OLO_CORE_ASSERT(sourceHandle.IsValid(), "Cannot create a new version from an invalid framebuffer handle");

        const auto sourceResource = m_Graph.GetResourceName(sourceHandle);
        if (sourceResource.IsEmpty())
        {
            OLO_CORE_ERROR("RGBuilder::WriteNewVersion: pass='{}' framebuffer handle (idx={}, gen={}) resolved to empty resource name — handle is stale or resource was never imported",
                           m_CurrentPassName.ToView(), sourceHandle.Index, sourceHandle.Generation);
            return {};
        }

        const auto versionedName = BuildVersionedResourceName(sourceResource.ToView(), versionTag);
        auto versionHandle = m_Graph.CreateVersionedFramebufferHandle(sourceHandle, versionedName, m_CurrentPassName.ToView());
        if (!versionHandle.IsValid())
        {
            OLO_CORE_ERROR("RGBuilder::WriteNewVersion: pass='{}' failed to create framebuffer version '{}' from '{}'",
                           m_CurrentPassName.ToView(), versionedName, sourceResource.ToView());
            return {};
        }

        Write(versionHandle, usage);
        return versionHandle;
    }

    RGBufferHandle RGBuilder::WriteNewVersion(
        const RGBufferHandle sourceHandle,
        const RGWriteUsage usage,
        std::string_view versionTag)
    {
        OLO_CORE_ASSERT(sourceHandle.IsValid(), "Cannot create a new version from an invalid buffer handle");

        const auto sourceResource = m_Graph.GetResourceName(sourceHandle);
        if (sourceResource.IsEmpty())
        {
            OLO_CORE_ERROR("RGBuilder::WriteNewVersion: pass='{}' buffer handle (idx={}, gen={}) resolved to empty resource name — handle is stale or resource was never imported",
                           m_CurrentPassName.ToView(), sourceHandle.Index, sourceHandle.Generation);
            return {};
        }

        const auto versionedName = BuildVersionedResourceName(sourceResource.ToView(), versionTag);
        auto versionHandle = m_Graph.CreateVersionedBufferHandle(sourceHandle, versionedName, m_CurrentPassName.ToView());
        if (!versionHandle.IsValid())
        {
            OLO_CORE_ERROR("RGBuilder::WriteNewVersion: pass='{}' failed to create buffer version '{}' from '{}'",
                           m_CurrentPassName.ToView(), versionedName, sourceResource.ToView());
            return {};
        }

        Write(versionHandle, usage);
        return versionHandle;
    }

    RGTextureHandle RGBuilder::CreateFramebufferAttachmentView(
        std::string_view name,
        const RGFramebufferHandle framebufferHandle,
        const u32 colorAttachmentIndex)
    {
        return m_Graph.CreateFramebufferAttachmentView(name, framebufferHandle, colorAttachmentIndex);
    }

    RGTextureHandle RGBuilder::CreateFramebufferDepthAttachmentView(
        std::string_view name,
        const RGFramebufferHandle framebufferHandle)
    {
        return m_Graph.CreateFramebufferDepthAttachmentView(name, framebufferHandle);
    }

    void RGBuilder::AllowSamePassReadWrite(
        const RGTextureHandle handle,
        const RGSubresourceRange& range)
    {
        OLO_CORE_ASSERT(handle.IsValid(), "Cannot declare same-pass read/write for an invalid texture handle");

        const auto resourceName = m_Graph.GetResourceName(handle);
        if (resourceName.IsEmpty())
        {
            OLO_CORE_ERROR("RGBuilder::AllowSamePassReadWrite: pass='{}' texture handle (idx={}, gen={}) resolved to empty resource name — handle is stale or resource was never imported",
                           m_CurrentPassName.ToView(), handle.Index, handle.Generation);
            return;
        }

        RecordFeedback(resourceName.ToView(), range);
    }

    void RGBuilder::AllowSamePassReadWrite(
        const RGFramebufferHandle handle)
    {
        OLO_CORE_ASSERT(handle.IsValid(), "Cannot declare same-pass read/write for an invalid framebuffer handle");

        const auto resourceName = m_Graph.GetResourceName(handle);
        if (resourceName.IsEmpty())
        {
            OLO_CORE_ERROR("RGBuilder::AllowSamePassReadWrite: pass='{}' framebuffer handle (idx={}, gen={}) resolved to empty resource name — handle is stale or resource was never imported",
                           m_CurrentPassName.ToView(), handle.Index, handle.Generation);
            return;
        }

        RecordFeedback(resourceName.ToView(), RGSubresourceRange::Full());
    }

    void RGBuilder::AllowSamePassReadWrite(
        const RGBufferHandle handle,
        const RGSubresourceRange& range)
    {
        OLO_CORE_ASSERT(handle.IsValid(), "Cannot declare same-pass read/write for an invalid buffer handle");

        const auto resourceName = m_Graph.GetResourceName(handle);
        if (resourceName.IsEmpty())
        {
            OLO_CORE_ERROR("RGBuilder::AllowSamePassReadWrite: pass='{}' buffer handle (idx={}, gen={}) resolved to empty resource name — handle is stale or resource was never imported",
                           m_CurrentPassName.ToView(), handle.Index, handle.Generation);
            return;
        }

        RecordFeedback(resourceName.ToView(), range);
    }

    // -------------------------------------------------------------------
    // Create operations
    // -------------------------------------------------------------------

    RGTextureHandle RGBuilder::CreateTexture(
        std::string_view name,
        const RGResourceDesc& desc)
    {
        return m_Graph.AllocateTransientTextureHandle(name, desc);
    }

    RGFramebufferHandle RGBuilder::CreateFramebuffer(
        std::string_view name,
        const RGResourceDesc& desc)
    {
        return m_Graph.AllocateTransientFramebufferHandle(name, desc);
    }

    RGBufferHandle RGBuilder::CreateBuffer(
        std::string_view name,
        const RGResourceDesc& desc)
    {
        return m_Graph.AllocateTransientBufferHandle(name, desc);
    }

    // -------------------------------------------------------------------
    // Import operations
    // -------------------------------------------------------------------

    RGTextureHandle RGBuilder::ImportTexture(
        std::string_view name,
        u32 textureID,
        const RGResourceDesc& desc)
    {
        return m_Graph.ImportTexture(name, textureID, desc);
    }

    RGTextureHandle RGBuilder::ImportTextureHandle(
        std::string_view name,
        RHI::ResourceHandle texture,
        const RGResourceDesc& desc)
    {
        return m_Graph.ImportTextureHandle(name, texture, desc);
    }

    RGFramebufferHandle RGBuilder::ImportFramebuffer(
        std::string_view name,
        const Ref<Framebuffer>& fb,
        const RGResourceDesc& desc)
    {
        return m_Graph.ImportFramebuffer(name, fb, desc);
    }

    RGBufferHandle RGBuilder::ImportBuffer(
        std::string_view name,
        u32 bufferID,
        const RGResourceDesc& desc)
    {
        return m_Graph.ImportBuffer(name, bufferID, desc);
    }

    RGBufferHandle RGBuilder::ImportBufferHandle(
        std::string_view name,
        RHI::ResourceHandle buffer,
        const RGResourceDesc& desc)
    {
        return m_Graph.ImportBufferHandle(name, buffer, desc);
    }

    // -------------------------------------------------------------------
    // Extract operations
    // -------------------------------------------------------------------

    void RGBuilder::ExtractTexture(
        RGTextureHandle handle,
        std::function<void(u32)> callback)
    {
        m_Graph.ExtractTexture(handle, callback);
    }

    void RGBuilder::ExtractFramebuffer(
        RGFramebufferHandle handle,
        std::function<void(Ref<Framebuffer>)> callback)
    {
        m_Graph.ExtractFramebuffer(handle, callback);
    }

    void RGBuilder::RegisterExternalTextureSink(
        const RGTextureHandle sourceHandle,
        const RHI::ResourceHandle texture,
        const u32 width,
        const u32 height,
        bool* const validFlag)
    {
        OLO_CORE_ASSERT(sourceHandle.IsValid(), "Cannot register an external sink from an invalid texture handle");

        if (const auto resourceName = m_Graph.GetResourceName(sourceHandle); resourceName.IsEmpty())
        {
            OLO_CORE_ERROR("RGBuilder::RegisterExternalTextureSink: pass='{}' texture handle (idx={}, gen={}) resolved to empty resource name — handle is stale or resource was never imported",
                           m_CurrentPassName.ToView(), sourceHandle.Index, sourceHandle.Generation);
            return;
        }

        m_Graph.RegisterExternalTextureSink(sourceHandle, texture, width, height, validFlag);
    }

    void RGBuilder::RegisterExternalTextureSink(
        const RGFramebufferHandle sourceHandle,
        const RHI::ResourceHandle texture,
        const u32 width,
        const u32 height,
        const u32 colorAttachmentIndex,
        bool* const validFlag)
    {
        OLO_CORE_ASSERT(sourceHandle.IsValid(), "Cannot register an external sink from an invalid framebuffer handle");

        if (const auto resourceName = m_Graph.GetResourceName(sourceHandle); resourceName.IsEmpty())
        {
            OLO_CORE_ERROR("RGBuilder::RegisterExternalTextureSink: pass='{}' framebuffer handle (idx={}, gen={}) resolved to empty resource name — handle is stale or resource was never imported",
                           m_CurrentPassName.ToView(), sourceHandle.Index, sourceHandle.Generation);
            return;
        }

        m_Graph.RegisterExternalTextureSink(sourceHandle, texture, width, height, colorAttachmentIndex, validFlag);
    }

    void RGBuilder::ExtractHistoryTexture(
        std::string_view historyResource,
        const RGTextureHandle sourceHandle)
    {
        OLO_CORE_ASSERT(sourceHandle.IsValid(), "Cannot extract history from an invalid texture handle");

        if (const auto resourceName = m_Graph.GetResourceName(sourceHandle); resourceName.IsEmpty())
        {
            OLO_CORE_ERROR("RGBuilder::ExtractHistoryTexture: pass='{}' texture handle (idx={}, gen={}) resolved to empty resource name — handle is stale or resource was never imported",
                           m_CurrentPassName.ToView(), sourceHandle.Index, sourceHandle.Generation);
            return;
        }

        m_Graph.ExtractHistoryTexture(historyResource, sourceHandle);
    }

    void RGBuilder::ExtractHistoryTexture(
        std::string_view historyResource,
        const RGFramebufferHandle sourceHandle,
        const u32 colorAttachmentIndex)
    {
        OLO_CORE_ASSERT(sourceHandle.IsValid(), "Cannot extract history from an invalid framebuffer handle");

        if (const auto resourceName = m_Graph.GetResourceName(sourceHandle); resourceName.IsEmpty())
        {
            OLO_CORE_ERROR("RGBuilder::ExtractHistoryTexture: pass='{}' framebuffer handle (idx={}, gen={}) resolved to empty resource name — handle is stale or resource was never imported",
                           m_CurrentPassName.ToView(), sourceHandle.Index, sourceHandle.Generation);
            return;
        }

        m_Graph.ExtractHistoryTexture(historyResource, sourceHandle, colorAttachmentIndex);
    }

} // namespace OloEngine
