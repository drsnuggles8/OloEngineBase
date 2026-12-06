#include "OloEnginePCH.h"
#include "OloEngine/Content/ContentDefinitionsAsset.h"

#include "OloEngine/Asset/AssetExtensions.h"
#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Serialization/FileStream.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>

namespace OloEngine
{
    namespace
    {
        FString DisplayPath(const std::filesystem::path& path)
        {
            return FString(path.generic_string());
        }

        // The whole file, or nothing. It reads to the end (a file that grew since
        // file_size is read in full) and fails on a short read (one that shrank or
        // could not be read), so a prefix is never mistaken for the source.
        std::optional<std::string> ReadWholeFile(const std::filesystem::path& path)
        {
            std::error_code ec;
            const auto size = std::filesystem::file_size(path, ec);
            if (ec)
                return std::nullopt;
            std::ifstream file(path, std::ios::binary);
            if (!file.is_open())
                return std::nullopt;
            std::string text(static_cast<sizet>(size), '\0');
            if (size > 0 && (!file.read(text.data(), static_cast<std::streamsize>(size)) ||
                             file.gcount() != static_cast<std::streamsize>(size)))
                return std::nullopt;
            text.append(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
            if (file.bad())
                return std::nullopt;
            return text;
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
        const auto text = ReadWholeFile(path);
        if (!text)
        {
            OLO_CORE_ERROR("ContentDefinitionsSerializer::TryLoadData - cannot read all of {}", path.string());
            return false;
        }

        auto content = Ref<ContentDefinitionsAsset>::Create(DisplayPath(metadata.FilePath), FString(*text));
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
        if (!stream.IsStreamGood())
        {
            OLO_CORE_ERROR("ContentDefinitionsSerializer::SerializeToAssetPack - writing asset {} failed", static_cast<u64>(handle));
            return false;
        }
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
        // ReadString reports nothing: a truncated record leaves the stream bad, and
        // one over its length limit comes back empty. A packed definition file is
        // never empty (the pack copies a file that loaded), so empty is a failure too.
        if (!stream.IsStreamGood() || sourcePath.empty() || text.empty())
        {
            OLO_CORE_ERROR("ContentDefinitionsSerializer::DeserializeFromAssetPack - asset {} could not be read from the pack "
                           "(truncated, over the length limit, or empty)",
                           static_cast<u64>(assetInfo.Handle));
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

        SortSources(collected.Sources);
        return collected;
    }

    CollectedContentSources CollectContentSourcesFromDirectory(const std::filesystem::path& projectDirectory,
                                                               const std::filesystem::path& assetDirectory)
    {
        OLO_PROFILE_FUNCTION();
        CollectedContentSources collected;
        std::error_code ec;
        for (auto it = std::filesystem::recursive_directory_iterator(assetDirectory, ec);
             !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
        {
            std::error_code fileEc;
            // The classifier the editor registers files with (case-insensitive), so
            // the server reads exactly the files the editor would.
            if (!it->is_regular_file(fileEc) || AssetExtensions::GetAssetTypeFromPath(it->path().string()) != AssetType::ContentDefinitions)
                continue;
            const FString path = DisplayPath(it->path().lexically_relative(projectDirectory));
            const auto text = ReadWholeFile(it->path());
            if (!text)
            {
                ContentError error;
                error.File = path;
                error.Message = FString("could not be read");
                collected.Errors.Add(std::move(error));
                continue;
            }
            collected.Sources.Add({ path, FString(*text) });
        }
        if (ec)
        {
            ContentError error;
            error.File = DisplayPath(assetDirectory);
            error.Message = FString(std::format("could not be listed: {}", ec.message()));
            collected.Errors.Add(std::move(error));
        }
        SortSources(collected.Sources);
        return collected;
    }

    void SortSources(TArray<ContentSource>& sources)
    {
        // The set has no order; sorting keeps Build's input, and so the order of
        // its messages, the same on every run. The fingerprint never depended on it.
        std::ranges::sort(std::span<ContentSource>(sources.GetData(), static_cast<sizet>(sources.Num())), {},
                          [](const ContentSource& source)
                          { return source.Path.ToView(); });
    }
} // namespace OloEngine
