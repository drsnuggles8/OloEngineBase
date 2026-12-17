#pragma once

#include "OloEngine/Asset/Asset.h"
#include "OloEngine/Asset/AssetSerializer.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/UI/UIShapeStyle.h"

#include <glm/vec4.hpp>
#include <string>
#include <unordered_map>

namespace OloEngine
{
    struct UIStyle
    {
        glm::vec4 Background{ 0.1f, 0.1f, 0.1f, 1.0f };
        glm::vec4 Foreground{ 1.0f };
        glm::vec4 Accent{ 0.2f, 0.5f, 0.8f, 1.0f };
        f32 FontSize = 16.0f;
        AssetHandle Font{ 0 };
        AssetHandle Icon{ 0 };
        UIShapeStyle Shape;
    };

    // Immutable once imported. Reimport replaces the asset, so deleting a
    // style never leaves old colours written into a scene or save.
    class UITheme : public Asset
    {
      public:
        static AssetType GetStaticType()
        {
            return AssetType::UITheme;
        }
        AssetType GetAssetType() const override
        {
            return GetStaticType();
        }

        [[nodiscard]] static Ref<UITheme> Parse(const std::string& yaml);
        [[nodiscard]] const auto& Styles() const
        {
            return m_Styles;
        }
        [[nodiscard]] const FString& Source() const
        {
            return m_Source;
        }

      private:
        FString m_Source;
        std::unordered_map<std::string, UIStyle> m_Styles;
    };

    class UIThemeSerializer : public AssetSerializer
    {
      public:
        bool Serialize(const AssetMetadata& metadata, const Ref<Asset>& asset) const override;
        bool TryLoadData(const AssetMetadata& metadata, Ref<Asset>& asset) const override;
        bool SerializeToAssetPack(AssetHandle handle, FileStreamWriter& stream, AssetSerializationInfo& info) const override;
        bool SerializeToAssetPack(const Ref<UITheme>& theme, FileStreamWriter& stream, AssetSerializationInfo& info) const;
        Ref<Asset> DeserializeFromAssetPack(FileStreamReader& stream, const AssetPackFile::AssetInfo& info) const override;
        bool CanDeserializeFromAssetPackOffThread() const override
        {
            return true;
        }
    };
} // namespace OloEngine
