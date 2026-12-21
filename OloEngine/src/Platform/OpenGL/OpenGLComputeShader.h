#pragma once
#include "OloEngine/Containers/String.h"

#include "OloEngine/Renderer/RHI/RHIResourceRegistry.h"
#include "OloEngine/Renderer/ComputeShader.h"
#include <glad/gl.h>

#include <unordered_map>

namespace OloEngine
{
    class OpenGLComputeShader : public ComputeShader
    {
      public:
        explicit OpenGLComputeShader(const std::string& filepath);
        OpenGLComputeShader(const std::string& name, const std::string& source);
        ~OpenGLComputeShader() override;

        void Bind() const override;
        void Unbind() const override;

        void SetInt(const std::string& name, int value) const override;
        void SetUint(const std::string& name, u32 value) const override;
        void SetIntArray(const std::string& name, int* values, u32 count) const override;
        void SetFloat(const std::string& name, f32 value) const override;
        void SetFloat2(const std::string& name, const glm::vec2& value) const override;
        void SetFloat3(const std::string& name, const glm::vec3& value) const override;
        void SetFloat4(const std::string& name, const glm::vec4& value) const override;
        void SetMat4(const std::string& name, const glm::mat4& value) const override;

        [[nodiscard]] bool IsValid() const override
        {
            return m_IsValid;
        }
        [[nodiscard]] u32 GetRendererID() const override
        {
            return m_RendererID;
        }

        [[nodiscard]] RHI::ResourceHandle GetRHIHandle() const override
        {
            return m_RHIHandle.Get();
        }
        [[nodiscard]] std::string GetName() const override
        {
            return m_Name.ToStdString();
        }
        [[nodiscard]] std::string GetFilePath() const override
        {
            return m_FilePath.ToStdString();
        }

        bool Reload() override;

      private:
        // False when neither the bindless branch nor the slot-based retry built.
        // Only the in-memory constructor asserts. Files can be repaired and reloaded.
        bool Compile(const std::string& source, bool assertOnFailure = true);
        // Split out of Compile so the bindless branch can retry with the plain
        // source and still reach exactly the same link/label/track path — a second
        // copy of it is how the two builds would drift.
        // False, with the program and `shader` deleted, when the link fails.
        [[nodiscard]] bool Link(u32 shader, const std::string& source);

        [[nodiscard]] GLint GetUniformLocation(const std::string& name) const;

      private:
        u32 m_RendererID = 0;
        // Generation-checked identity for m_RendererID above, kept in
        // lockstep by m_RHIHandle.Sync() at every site that assigns the
        // native name. RAII retires the entry, so a handle to a destroyed
        // object can never resolve to a recycled GL name (issue #691).
        RHI::ScopedResourceHandle m_RHIHandle;
        bool m_IsValid = false;
        // Whether this program was built with the heap-bindless branch enabled
        // (issue #691). Read by Bind, which publishes it through
        // Shader::SetBoundProgramBindless so the binding seam knows whether the
        // program in flight reads the offset table or its own image units.
        //
        // A compute shader needs NO separate raw-GLSL route the way a graphics
        // shader does — Compile() has always fed include-resolved GLSL straight to
        // glShaderSource, never through shaderc — so "the bindless variant" here
        // is just the prologue injection, not a second compile path.
        bool m_IsBindlessVariant = false;
        FString m_Name;
        FString m_FilePath;
        mutable std::unordered_map<std::string, GLint> m_UniformLocationCache;
        // What Link booked with the memory tracker, so a failed Reload can re-book it.
        sizet m_TrackedBytes = 0;
    };
} // namespace OloEngine
