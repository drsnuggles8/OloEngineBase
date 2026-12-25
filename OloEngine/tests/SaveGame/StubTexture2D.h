#pragma once

#include "OloEngine/Renderer/Texture.h"

#include <format>
#include <string>
#include <string_view>

namespace OloEngine::Tests
{
    // A 1x1 texture without a GPU, for tests where only its identity matters. It
    // cannot be read back; override GetData where that matters.
    class StubTexture2D : public Texture2D
    {
      public:
        explicit StubTexture2D(u64 handle)
            : m_Path(std::format("textures/seeded_{}.png", handle))
        {
            SetHandle(AssetHandle(handle));
        }

        const TextureSpecification& GetSpecification() const override
        {
            return m_Spec;
        }
        u32 GetWidth() const override
        {
            return 1u;
        }
        u32 GetHeight() const override
        {
            return 1u;
        }
        u32 GetRendererID() const override
        {
            return 0u;
        }
        RHI::ResourceHandle GetRHIHandle() const override
        {
            return {};
        }
        std::string_view GetPath() const override
        {
            return m_Path;
        }
        void SetData(void*, u32) override {}
        void Invalidate(std::string_view, u32, u32, const void*, u32) override {}
        void Bind(u32) const override {}
        bool IsLoaded() const override
        {
            return true;
        }
        bool HasAlphaChannel() const override
        {
            return false;
        }
        bool GetData(TArray64<u8>&, u32) const override
        {
            return false;
        }
        AssetType GetAssetType() const override
        {
            return AssetType::Texture2D;
        }
        void SubImage(u32, u32, u32, u32, const void*, u32) override {}
        u32 GetMipLevelCount() const override
        {
            return 1u;
        }
        bool RegenerateMips() override
        {
            return true;
        }
        void SetAlphaCoverageCutoff(f32) override {}
        f32 GetAlphaCoverageCutoff() const override
        {
            return 0.0f;
        }
        void Resize(u32, u32) override {}

      private:
        TextureSpecification m_Spec{ .Width = 1, .Height = 1 };
        std::string m_Path;
    };
} // namespace OloEngine::Tests
