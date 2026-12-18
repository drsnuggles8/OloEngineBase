#include "OloEnginePCH.h"
#include "OloEngine/UI/UITheme.h"
#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Serialization/FileStream.h"

#include <yaml-cpp/yaml.h>
#include <cmath>
#include <filesystem>
#include <fstream>

namespace OloEngine
{
    namespace
    {
        constexpr u64 kMaxThemeBytes = 1024 * 1024;

        bool ReadColor(const YAML::Node& node, glm::vec4& color)
        {
            if (!node)
                return true;
            if (!node.IsSequence() || node.size() != 4)
                return false;
            for (int i = 0; i < 4; ++i)
            {
                color[i] = node[i].as<f32>();
                if (!std::isfinite(color[i]) || color[i] < 0 || color[i] > 1)
                    return false;
            }
            return true;
        }
    } // namespace

    Ref<UITheme> UITheme::Parse(const std::string& yaml)
    {
        if (yaml.empty() || yaml.size() > kMaxThemeBytes)
            return nullptr;
        try
        {
            const auto styles = YAML::Load(yaml)["Styles"];
            if (!styles.IsMap() || styles.size() == 0)
                return nullptr;
            auto theme = Ref<UITheme>::Create();
            for (const auto& pair : styles)
            {
                const auto key = pair.first.as<std::string>();
                const auto& node = pair.second;
                UIStyle style;
                if (key.empty() || !node.IsMap() || !ReadColor(node["Background"], style.Background) ||
                    !ReadColor(node["Foreground"], style.Foreground) || !ReadColor(node["Accent"], style.Accent))
                    return nullptr;
                const auto shape = UIShapeStyle::Parse(node);
                if (!shape)
                    return nullptr;
                style.Shape = *shape;
                if (node["FontSize"])
                    style.FontSize = node["FontSize"].as<f32>();
                if (node["Font"])
                    style.Font = node["Font"].as<u64>();
                if (node["Icon"])
                    style.Icon = node["Icon"].as<u64>();
                if (!std::isfinite(style.FontSize) || style.FontSize < 1 || style.FontSize > 512 ||
                    !theme->m_Styles.emplace(key, style).second)
                    return nullptr;
            }
            theme->m_Source = FString(yaml);
            return theme;
        }
        catch (const YAML::Exception&)
        {
            return nullptr;
        }
    }

    bool UIThemeSerializer::Serialize(const AssetMetadata& metadata, const Ref<Asset>& asset) const
    {
        const auto theme = asset.As<UITheme>();
        return theme && FileSystem::WriteFileAtomically(Project::GetProjectDirectory() / metadata.FilePath,
                                                        theme->Source().ToView(), { .TextMode = false, .CreateParentDirectories = true, .BeforeReplace = {} });
    }

    bool UIThemeSerializer::TryLoadData(const AssetMetadata& metadata, Ref<Asset>& asset) const
    {
        const auto path = Project::GetProjectDirectory() / metadata.FilePath;
        std::error_code ec;
        const auto size = std::filesystem::file_size(path, ec);
        if (ec || size == 0 || size > kMaxThemeBytes)
            return false;
        std::ifstream input(path, std::ios::binary);
        std::string yaml(static_cast<sizet>(size), '\0');
        if (!input.read(yaml.data(), static_cast<std::streamsize>(size)) || input.peek() != std::char_traits<char>::eof())
            return false;
        auto theme = UITheme::Parse(yaml);
        if (!theme)
        {
            OLO_CORE_ERROR("Invalid UI theme at {}", path.string());
            return false;
        }
        theme->SetHandle(metadata.Handle);
        asset = theme;
        return true;
    }

    bool UIThemeSerializer::SerializeToAssetPack(AssetHandle handle, FileStreamWriter& stream, AssetSerializationInfo& info) const
    {
        return SerializeToAssetPack(AssetManager::GetAsset<UITheme>(handle), stream, info);
    }

    bool UIThemeSerializer::SerializeToAssetPack(const Ref<UITheme>& theme, FileStreamWriter& stream, AssetSerializationInfo& info) const
    {
        if (!theme)
            return false;
        const auto bytes = theme->Source().ToView();
        info.Offset = stream.GetStreamPosition();
        stream.WriteData(bytes.data(), bytes.size());
        info.Size = bytes.size();
        return stream.IsStreamGood();
    }

    Ref<Asset> UIThemeSerializer::DeserializeFromAssetPack(FileStreamReader& stream, const AssetPackFile::AssetInfo& info) const
    {
        if (info.PackedSize == 0 || info.PackedSize > kMaxThemeBytes)
            return nullptr;
        std::string yaml(static_cast<sizet>(info.PackedSize), '\0');
        if (!stream.ReadData(yaml.data(), yaml.size()) || !stream.IsStreamGood())
            return nullptr;
        auto theme = UITheme::Parse(yaml);
        if (theme)
            theme->SetHandle(info.Handle);
        return theme;
    }
} // namespace OloEngine
