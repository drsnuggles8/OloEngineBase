#include "OloEnginePCH.h"
#include "OloEngine/Core/LaunchProgress.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/UniformBlockContract.h"

#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Renderer.h"
#include "Platform/OpenGL/OpenGLShader.h"

#if OLO_WITH_VULKAN
// Sanctioned factory-include pattern (rhi-abstraction-boundary.md): this
// OLO_WITH_VULKAN-guarded factory TU may see Platform/Vulkan/ headers.
#include "Platform/Vulkan/VulkanDevice.h"
#include "Platform/Vulkan/VulkanShader.h"
#endif

#include <unordered_set>

namespace OloEngine
{
    namespace
    {
        // Not atomic: written and read only from the render thread, once per
        // program bind. See Shader.h.
        bool s_BoundProgramIsBindless = false;

        // Native program ids whose program was built through the bindless route.
        //
        // WHY A REGISTRY AND NOT JUST THE FLAG ABOVE. `OpenGLShader::Bind()`
        // publishes the flag from its own `m_IsBindlessVariant`, but the command
        // layer does not go through it: `CommandDispatch` binds programs by
        // handle through `RendererAPI::BindShaderProgram`, which reaches
        // `glUseProgram` without any Shader object in sight. The flag was
        // therefore STALE for every command-dispatched draw — carrying whatever
        // the last post-process shader happened to set.
        //
        // That is not a cosmetic staleness; it renders wrong in both directions:
        //   * stale TRUE for an unconverted program -> the binding seam records an
        //     offset and SKIPS the bind, so the shader's sampler unit is empty.
        //   * stale FALSE for a converted program -> the seam binds the texture,
        //     but the shader reads an OFFSET that was never written.
        // The second is what turned the editor's sky black with the heap on.
        //
        // Keyed on the NATIVE id because that is what both BindShaderProgram
        // overloads funnel into, and it is the only identity available at the
        // point the publication has to happen.
        // Both sets are deliberately LEAKED (never destroyed) rather than
        // namespace-scope objects � issue #1088's ordering hazard, in the one
        // shape that is worse than a Meyers singleton.
        //
        // Shader::UnregisterProgram erases from both, and it is called from the
        // FrameResourceManager deletion lambda that ~OpenGLShader submits. When
        // a shader is released during STATIC DESTRUCTION that lambda runs
        // synchronously (the manager is already shut down), so these sets are
        // touched from a static destructor.
        //
        // As namespace-scope objects their teardown order against the
        // ShaderLibrary statics in OTHER translation units is not merely late,
        // it is UNSPECIFIED � the standard does not order dynamic
        // initialisation across TUs at all. That is unfixable by moving code
        // around; the only reliable answer is for these to outlive every
        // shader. They hold plain u32 ids, so there is nothing to release.
        std::unordered_set<u32>& BindlessPrograms()
        {
            static auto* s_Set = new std::unordered_set<u32>();
            return *s_Set;
        }

        // Parallel to BindlessPrograms and deliberately SEPARATE — see
        // Shader::ReadsMaterialHeapOffsets for why one set cannot answer both.
        std::unordered_set<u32>& MaterialOffsetPrograms()
        {
            static auto* s_Set = new std::unordered_set<u32>();
            return *s_Set;
        }
        // Vulkan recording workers bind their own shaders. Material uploads must use
        // the shader selected on this thread, not the render thread's last bind.
        thread_local bool s_BoundProgramReadsMaterialOffsets = false;
    } // namespace

    auto Shader::IsBoundProgramBindless() -> bool
    {
        return s_BoundProgramIsBindless;
    }

    void Shader::SetBoundProgramBindless(const bool bindless)
    {
        s_BoundProgramIsBindless = bindless;
    }

    void Shader::RegisterProgramBindless(const u32 programID, const bool bindless)
    {
        if (programID == 0u)
        {
            return;
        }
        if (bindless)
        {
            BindlessPrograms().insert(programID);
        }
        else
        {
            // Erase rather than skip: a reload can turn a bindless program back
            // into a slot-based one, and GL reissues freed program names — so a
            // stale entry would mark an unrelated future program bindless.
            BindlessPrograms().erase(programID);
        }
    }

    void Shader::UnregisterProgram(const u32 programID)
    {
        // BOTH sets, unconditionally. GL reissues freed program names, so an entry
        // left in either would mark an unrelated future program.
        BindlessPrograms().erase(programID);
        MaterialOffsetPrograms().erase(programID);
        // ...and the backend's record of the blocks this program reads, for the
        // same reason (ADR 0025 section 5a).
        BindingContract::NotifyProgramRetired(programID);
    }

    auto Shader::ReadsMaterialHeapOffsets() -> bool
    {
        return s_BoundProgramReadsMaterialOffsets;
    }

    void Shader::SetBoundProgramMaterialOffsets(const bool reads)
    {
        s_BoundProgramReadsMaterialOffsets = reads;
    }

    void Shader::RegisterProgramMaterialOffsets(const u32 programID, const bool reads)
    {
        if (programID == 0u)
        {
            return;
        }
        if (reads)
        {
            MaterialOffsetPrograms().insert(programID);
        }
        else
        {
            MaterialOffsetPrograms().erase(programID);
        }
    }

    auto Shader::ProgramReadsMaterialOffsets(const u32 programID) -> bool
    {
        return MaterialOffsetPrograms().contains(programID);
    }

    auto Shader::IsProgramBindless(const u32 programID) -> bool
    {
        return BindlessPrograms().contains(programID);
    }

    auto Shader::AnyBindlessProgramsExist() -> bool
    {
        return !BindlessPrograms().empty();
    }

    std::string Shader::NameFromFilePath(const std::string_view filepath)
    {
        const sizet slash = filepath.find_last_of("/\\");
        const std::string_view file = slash == std::string_view::npos ? filepath : filepath.substr(slash + 1);
        // A dot at the start of the file name begins the name, not an extension.
        const sizet dot = file.rfind('.');
        return std::string(dot == std::string_view::npos || dot == 0 ? file : file.substr(0, dot));
    }

    Ref<Shader> Shader::Create(const std::string& filepath)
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
                // #691: direct SPIR-V consumption, no cross-compile
                // hop. A Vulkan shader cannot exist without a device.
                if (VulkanDevice::Get() != nullptr)
                {
                    return Ref<Shader>(new VulkanShader(filepath));
                }
#endif
                OLO_CORE_ASSERT(false, "RendererAPI::Vulkan: no VulkanDevice is up (or OLO_WITH_VULKAN is compiled out) — cannot create a Vulkan shader!");
                return nullptr;
            }
            case RendererAPI::API::OpenGL:
            {
                // No device: see Texture2D::Create. A material or shader graph a
                // headless host loads asks for one.
                if (!RenderCommand::IsDeviceAvailable())
                {
                    OLO_CORE_WARN("Shader: no graphics device, so '{}' is not compiled", filepath);
                    return nullptr;
                }
                auto shader = Ref<OpenGLShader>::Create(filepath);
                // Initialize the resource registry after construction — only if
                // the shader is already fully linked (sync path or cache hit).
                // For async shaders, this is deferred to PollPendingShaders().
                if (shader->IsReady())
                    static_cast<OpenGLShader*>(shader.get())->InitializeResourceRegistry(shader);
                return shader;
            }
        }

        OLO_CORE_ASSERT(false, "Unknown RendererAPI!");
        return nullptr;
    }

    Ref<Shader> Shader::Create(const std::string& name, const std::string& vertexSrc, const std::string& fragmentSrc)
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
                if (VulkanDevice::Get() != nullptr)
                {
                    return Ref<Shader>(new VulkanShader(name, vertexSrc, fragmentSrc));
                }
#endif
                OLO_CORE_ASSERT(false, "RendererAPI::Vulkan: no VulkanDevice is up (or OLO_WITH_VULKAN is compiled out) — cannot create a Vulkan shader!");
                return nullptr;
            }
            case RendererAPI::API::OpenGL:
            {
                if (!RenderCommand::IsDeviceAvailable())
                {
                    OLO_CORE_WARN("Shader: no graphics device, so '{}' is not compiled", name);
                    return nullptr;
                }
                auto shader = Ref<OpenGLShader>::Create(name, vertexSrc, fragmentSrc);
                // Initialize the resource registry after construction
                if (shader->IsReady())
                    static_cast<OpenGLShader*>(shader.get())->InitializeResourceRegistry(shader);
                return shader;
            }
        }

        OLO_CORE_ASSERT(false, "Unknown RendererAPI!");
        return nullptr;
    }

    TArray<Ref<Shader>> Shader::PrepareBatch(std::span<const FString> filepaths, std::atomic<u32>* progressCounter)
    {
        switch (Renderer::GetAPI())
        {
            case RendererAPI::API::None:
            {
                OLO_CORE_ASSERT(false, "RendererAPI::None is currently not supported!");
                return {};
            }
            case RendererAPI::API::Vulkan:
                // No CPU-only prepare step on this backend, and Create()
                // touches the device/driver (vkCreateShaderModule) — must
                // not run on whatever background thread PrepareBatch() is
                // called from (issue #907 review). Leave every entry null;
                // FinalizeBatch() below does the real (sequential, render-
                // thread) Create() call for each. progressCounter has
                // nothing honest to report here — see the header comment.
                {
                    TArray<Ref<Shader>> result;
                    result.SetNum(static_cast<i32>(filepaths.size()));
                    return result;
                }
            case RendererAPI::API::OpenGL:
                return OpenGLShader::PrepareBatch(filepaths, progressCounter);
        }

        OLO_CORE_ASSERT(false, "Unknown RendererAPI!");
        return {};
    }

    TArray<Ref<Shader>> Shader::FinalizeBatch(std::span<const FString> filepaths, TArray<Ref<Shader>> prepared, std::span<const bool> alreadyFinal)
    {
        switch (Renderer::GetAPI())
        {
            case RendererAPI::API::None:
            {
                OLO_CORE_ASSERT(false, "RendererAPI::None is currently not supported!");
                return prepared;
            }
            case RendererAPI::API::Vulkan:
            {
                // PrepareBatch() deliberately left every entry null (see
                // above) — do the real Create() here instead, sequentially,
                // now that this is contractually the render thread.
                const sizet count = filepaths.size();
                TArray<Ref<Shader>> result;
                result.SetNum(static_cast<i32>(count));
                for (sizet i = 0; i < count; ++i)
                {
                    LaunchProgressChannel::Report({ "Creating shader modules", i, count });
                    if (i < alreadyFinal.size() && alreadyFinal[i])
                    {
                        result[i] = prepared[i]; // pack-loaded upstream — not exercised by Vulkan today, kept symmetric with OpenGL
                        continue;
                    }
                    result[i] = Create(filepaths[i].ToStdString());
                }
                return result;
            }
            case RendererAPI::API::OpenGL:
                return OpenGLShader::FinalizeBatch(std::move(prepared), alreadyFinal);
        }

        OLO_CORE_ASSERT(false, "Unknown RendererAPI!");
        return prepared;
    }
} // namespace OloEngine
