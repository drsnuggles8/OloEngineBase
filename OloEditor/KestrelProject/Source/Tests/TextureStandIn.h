#pragma once

#include "OloEngine/Renderer/Texture.h"

#include <string_view>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    // A texture for tests without a renderer to make one: it is loaded, and empty.
    class TextureStandIn final : public Texture2D
    {
      public:
        const TextureSpecification& GetSpecification() const override
        {
            return m_Specification;
        }
        u32 GetWidth() const override
        {
            return 1;
        }
        u32 GetHeight() const override
        {
            return 1;
        }
        u32 GetRendererID() const override
        {
            return 0;
        }
        RHI::ResourceHandle GetRHIHandle() const override
        {
            return {};
        }
        std::string_view GetPath() const override
        {
            return {};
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
            return true;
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
            return 1;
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
        TextureSpecification m_Specification;
    };
} // namespace Kestrel::Tests
