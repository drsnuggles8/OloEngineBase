#include "OloEnginePCH.h"
#include "OloEngine/Content/ContentDefinitionsAsset.h"

#include "OloEngine/Asset/AssetExtensions.h"
#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Serialization/FileStream.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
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

        std::optional<std::string> ReadWholeFile(const std::filesystem::path& path)
        {
            return ReadContentFile(path);
        }
    } // namespace

    std::optional<std::string> ReadContentFile(const std::filesystem::path& path)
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
        // The rest, if the file grew since file_size. istream::read reports an error
        // through badbit rather than throwing, so the check below sees it.
        char chunk[4096];
        while (file.read(chunk, sizeof(chunk)) || file.gcount() > 0)
            text.append(chunk, static_cast<sizet>(file.gcount()));
        if (file.bad())
            return std::nullopt;
        return text;
    }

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
            // A loose definition file deleted outside the editor stays registered (the
            // file watcher ignores removals); its definitions are gone with it.
            if (IsRemovedLooseContentFile(handle))
            {
                collected.RemovedFiles.Add(handle);
                continue;
            }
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

    FString ProjectRelativeContentPath(const std::filesystem::path& file, const std::filesystem::path& projectDirectory)
    {
        std::error_code fileEc;
        std::error_code projectEc;
        const std::filesystem::path resolvedFile = std::filesystem::weakly_canonical(file, fileEc);
        const std::filesystem::path resolvedProject = std::filesystem::weakly_canonical(projectDirectory, projectEc);
        if (fileEc || projectEc)
            return DisplayPath(file.lexically_normal().lexically_relative(projectDirectory.lexically_normal()));
        return DisplayPath(resolvedFile.lexically_relative(resolvedProject));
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
            // The classifier the editor registers files with (case-insensitive), so
            // the server reads exactly the files the editor would.
            if (AssetExtensions::GetAssetTypeFromPath(it->path().string()) != AssetType::ContentDefinitions)
                continue;
            const FString path = ProjectRelativeContentPath(it->path(), projectDirectory);
            std::error_code fileEc;
            const bool isFile = it->is_regular_file(fileEc);
            if (fileEc)
            {
                // A definition file whose status cannot be read is not skipped: the
                // content would be built without it.
                ContentError error;
                error.File = path;
                error.Message = FString(std::format("could not be checked: {}", fileEc.message()));
                collected.Errors.Add(std::move(error));
                continue;
            }
            if (!isFile)
                continue;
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

    bool IsRemovedLooseContentFile(AssetHandle handle)
    {
        // Only loose files can be deleted under a running manager; a packed asset
        // has no file of its own to check.
        if (!Project::HasAssetManager() || !Project::GetAssetManager().As<EditorAssetManager>())
            return false;
        const AssetMetadata metadata = AssetManager::GetAssetMetadata(handle);
        if (!metadata.IsValid())
            return false;
        std::error_code ec;
        const bool present = std::filesystem::exists(Project::GetProjectDirectory() / metadata.FilePath, ec);
        // A status error is not a deletion: the load reports it instead.
        return !ec && !present;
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
