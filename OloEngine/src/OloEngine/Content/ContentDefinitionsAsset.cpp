#include "OloEnginePCH.h"
#include "OloEngine/Content/ContentDefinitionsAsset.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Serialization/FileStream.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>

namespace OloEngine
{
    namespace
    {
        FString DisplayPath(const std::filesystem::path& path)
        {
            return FString(path.generic_string());
        }
    } // namespace

    bool ContentDefinitionsSerializer::Serialize(const AssetMetadata& metadata, const Ref<Asset>& asset) const
    {
        OLO_PROFILE_FUNCTION();
        const auto content = asset.As<ContentDefinitionsAsset>();
        if (!content)
        {
            OLO_CORE_ERROR("ContentDefinitionsSerializer::Serialize - the asset is not a content definitions asset ({})", metadata.FilePath.string());
            return false;
        }
        // Bytes back as they were read: TryLoadData keeps the file's line endings,
        // so a text-mode write would turn each CRLF into CR CR LF.
        const auto fullPath = Project::GetProjectDirectory() / metadata.FilePath;
        return FileSystem::WriteFileAtomically(fullPath, content->GetText().ToView(), { .TextMode = false, .CreateParentDirectories = true });
    }

    bool ContentDefinitionsSerializer::TryLoadData(const AssetMetadata& metadata, Ref<Asset>& asset) const
    {
        OLO_PROFILE_FUNCTION();
        const auto path = Project::GetProjectDirectory() / metadata.FilePath;
        std::ifstream file(path, std::ios::binary);
        if (!file.is_open())
        {
            OLO_CORE_ERROR("ContentDefinitionsSerializer::TryLoadData - cannot open {}", path.string());
            return false;
        }
        std::stringstream text;
        text << file.rdbuf();
        if (file.bad())
        {
            OLO_CORE_ERROR("ContentDefinitionsSerializer::TryLoadData - reading {} failed", path.string());
            return false;
        }

        auto content = Ref<ContentDefinitionsAsset>::Create(DisplayPath(metadata.FilePath), FString(text.str()));
        content->SetHandle(metadata.Handle);
        asset = content;
        return true;
    }

    bool ContentDefinitionsSerializer::SerializeToAssetPack(AssetHandle handle, FileStreamWriter& stream, AssetSerializationInfo& outInfo) const
    {
        OLO_PROFILE_FUNCTION();
        const auto content = AssetManager::GetAsset<ContentDefinitionsAsset>(handle);
        if (!content)
        {
            OLO_CORE_ERROR("ContentDefinitionsSerializer::SerializeToAssetPack - cannot load asset {}", static_cast<u64>(handle));
            return false;
        }
        outInfo.Offset = stream.GetStreamPosition();
        stream.WriteString(content->GetSourcePath().ToStdString());
        stream.WriteString(content->GetText().ToStdString());
        outInfo.Size = stream.GetStreamPosition() - outInfo.Offset;
        return true;
    }

    Ref<Asset> ContentDefinitionsSerializer::DeserializeFromAssetPack(FileStreamReader& stream, const AssetPackFile::AssetInfo& assetInfo) const
    {
        OLO_PROFILE_FUNCTION();
        stream.SetStreamPosition(assetInfo.PackedOffset);
        std::string sourcePath;
        std::string text;
        stream.ReadString(sourcePath);
        stream.ReadString(text);
        if (sourcePath.empty())
        {
            OLO_CORE_ERROR("ContentDefinitionsSerializer::DeserializeFromAssetPack - asset {} has no source path", static_cast<u64>(assetInfo.Handle));
            return nullptr;
        }
        auto content = Ref<ContentDefinitionsAsset>::Create(FString(sourcePath), FString(text));
        content->SetHandle(assetInfo.Handle);
        return content;
    }

    CollectedContentSources CollectContentSourcesFromAssetManager()
    {
        OLO_PROFILE_FUNCTION();
        CollectedContentSources collected;
        if (!Project::HasAssetManager())
            return collected;

        for (const AssetHandle handle : AssetManager::GetAllAssetsWithType<ContentDefinitionsAsset>())
        {
            const auto content = AssetManager::GetAsset<ContentDefinitionsAsset>(handle);
            if (!content)
            {
                const AssetMetadata metadata = AssetManager::GetAssetMetadata(handle);
                ContentError error;
                error.File = metadata.IsValid() ? DisplayPath(metadata.FilePath) : FString(std::format("<asset {}>", static_cast<u64>(handle)));
                error.Message = FString("is registered as a content definition file but could not be loaded");
                collected.Errors.Add(std::move(error));
                continue;
            }
            collected.Sources.Add({ content->GetSourcePath(), content->GetText() });
        }

        // The set has no order; sorting keeps Build's input, and so the order of
        // its messages, the same on every run. The fingerprint never depended on it.
        std::ranges::sort(std::span<ContentSource>(collected.Sources.GetData(), static_cast<sizet>(collected.Sources.Num())), {},
                          [](const ContentSource& source)
                          { return source.Path.ToView(); });
        return collected;
    }
} // namespace OloEngine
