#pragma once
#include "OloEngine/Containers/String.h"

#include "OloEngine/Renderer/RHI/RHITypes.h"
#include <functional>
#include <string>
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Asset/AssetTypes.h"
#include "OloEngine/Renderer/RendererResource.h"
#include "OloEngine/Renderer/ShaderPipelineState.h"
#include <glm/glm.hpp>

namespace OloEngine
{
    // @brief Compute shader abstraction.
    //
    // A compute shader is a single-stage programmable shader used for general-purpose
    // GPU computation (GPGPU). Unlike vertex/fragment shaders, compute shaders do not
    // participate in the rasterization pipeline; they are dispatched explicitly via
    // RendererAPI::DispatchCompute(). The source file should contain a single GLSL
    // compute shader (no #type stage tags required).
    class ComputeShader : public RendererResource
    {
      public:
        virtual ~ComputeShader() = default;

        virtual void Bind() const = 0;
        virtual void Unbind() const = 0;

        virtual void SetInt(const std::string& name, int value) const = 0;
        virtual void SetUint(const std::string& name, u32 value) const = 0;
        virtual void SetIntArray(const std::string& name, int* values, u32 count) const = 0;
        virtual void SetFloat(const std::string& name, f32 value) const = 0;
        virtual void SetFloat2(const std::string& name, const glm::vec2& value) const = 0;
        virtual void SetFloat3(const std::string& name, const glm::vec3& value) const = 0;
        virtual void SetFloat4(const std::string& name, const glm::vec4& value) const = 0;
        virtual void SetMat4(const std::string& name, const glm::mat4& value) const = 0;

        [[nodiscard]] virtual bool IsValid() const = 0;
        // Monotonic acknowledgement of recorded commands, not GPU completion.
        // Producers can refuse downstream reads after a dropped dispatch.
        // Backends without acknowledgement report zero conservatively.
        [[nodiscard]] virtual u64 GetRecordedDispatchCount() const
        {
            return 0u;
        }
        [[nodiscard]] virtual u32 GetRendererID() const = 0;

        // Generation-checked identity, minted by RHI::ResourceRegistry
        // (issue #691). Sibling of GetRendererID during the
        // migration: that one hands out the raw backend name and is deleted once
        // every caller has moved. Turning a handle back into a native object is
        // Platform/<Backend>/'s business.
        [[nodiscard]] virtual RHI::ResourceHandle GetRHIHandle() const = 0;
        [[nodiscard]] virtual std::string GetName() const = 0;
        [[nodiscard]] virtual std::string GetFilePath() const = 0;

        // Recompile from the source on disk. Returns true when the NEW program is
        // live, false when the reload failed. Same contract as Shader::Reload:
        // a backend may keep the previous program valid after a failed compile
        // (Vulkan does), so IsValid() alone cannot tell a failed reload apart.
        virtual bool Reload() = 0;

        // Shader::GetReloadRevision's twin: resource identity survives a reload,
        // so a history built from this program's output (a cached shadow layer
        // drawn from its cull, #2091) watches this instead. Render thread.
        [[nodiscard("Invalidate shader-dependent history when this revision changes")]] u64 GetReloadRevision() const noexcept
        {
            return m_ReloadRevision;
        }

        // The backend's pipeline objects built from this shader (issue #607);
        // see ShaderPipelineState.h. OpenGL keeps the untracked default.
        [[nodiscard]] virtual ShaderPipelineState GetPipelineState() const
        {
            return {};
        }

        // Asset interface
        static AssetType GetStaticType()
        {
            return AssetType::ComputeShader;
        }
        AssetType GetAssetType() const override
        {
            return GetStaticType();
        }

        static Ref<ComputeShader> Create(const std::string& filepath);
        static Ref<ComputeShader> CreateFromSource(const std::string& name, const std::string& source);

        // Result of the CPU-only load step of a compute shader: the source file
        // read from disk with its #include directives resolved. Holds no GPU
        // resources, so it can be produced on a worker thread.
        struct SourceLoadResult
        {
            std::string Name;   // Derived from the filename (no directory, no extension).
            std::string Source; // Fully preprocessed GLSL; empty when the load failed.

            [[nodiscard]] bool IsValid() const
            {
                return !Source.empty();
            }
        };

        // Read a compute shader file and resolve its #include directives. This is
        // pure disk + string work (no GPU calls), so it is safe to call from any
        // thread — it is the off-main-thread half of CreateFromFileAsync().
        // Returns an invalid result (empty Source) if the file cannot be read.
        static SourceLoadResult LoadSourceFromFile(const std::string& filepath);

        // Asynchronously create a compute shader from a file. The file read and
        // #include preprocessing run on a background worker thread; the GPU
        // program is then created on the main thread the next time
        // GPUResourceQueue::ProcessAll() runs, at which point `onReady` is invoked
        // (always on the main thread) with the created shader — or nullptr if the
        // file could not be read or compilation failed. This is the asynchronous
        // counterpart to the blocking Create(filepath).
        static void CreateFromFileAsync(std::string filepath, std::function<void(Ref<ComputeShader>)> onReady);

      protected:
        // Call only after a replacement program is live. A failed reload that
        // keeps the previous program must leave its revision unchanged.
        void MarkReloadSucceeded() noexcept
        {
            ++m_ReloadRevision;
        }

      private:
        u64 m_ReloadRevision = 0;
    };
} // namespace OloEngine
