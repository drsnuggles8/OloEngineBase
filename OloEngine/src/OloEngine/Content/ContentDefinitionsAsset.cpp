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
#include <limits>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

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
        // The file a path names once links and folder spellings are resolved; the
        // path itself when it cannot be resolved. Two names with one identity are
        // one file on disk.
        std::string FileIdentity(const std::filesystem::path& path)
        {
            std::error_code ec;
            const std::filesystem::path resolved = std::filesystem::weakly_canonical(path, ec);
            return (ec ? path.lexically_normal() : resolved).generic_string();
        }

        // One length-prefixed string of a packed record, read only inside the record:
        // the prefix must be read whole before its value is used, and the payload
        // must fit between the read position and `recordEnd`. ReadString checks
        // neither, so a corrupt length could take bytes from the next record of the
        // whole-pack stream, and a prefix cut off at EOF left its size unread.
        bool ReadPackedString(FileStreamReader& stream, u64 recordEnd, std::string& out)
        {
            u64 size = 0;
            if (!stream.ReadData(reinterpret_cast<char*>(&size), sizeof(size)) || !stream.IsStreamGood())
                return false;
            const u64 position = stream.GetStreamPosition();
            if (position > recordEnd || size > recordEnd - position || size > kMaxContentFileBytes)
                return false;
            out.resize(static_cast<sizet>(size));
            return size == 0 || (stream.ReadData(out.data(), static_cast<sizet>(size)) && stream.IsStreamGood());
        }
    } // namespace

    std::optional<std::string> ReadContentFile(const std::filesystem::path& path)
    {
        std::error_code ec;
        const auto size = std::filesystem::file_size(path, ec);
        if (ec || size > kMaxContentFileBytes)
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
        {
            text.append(chunk, static_cast<sizet>(file.gcount()));
            if (text.size() > kMaxContentFileBytes)
                return std::nullopt;
        }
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
        // The reader refuses an empty record (a packed file is never empty), so an
        // empty file fails the pack build here, by name, instead of cooking a record
        // no runtime can load.
        if (static_cast<u64>(content->GetText().Len()) > kMaxContentFileBytes)
        {
            OLO_CORE_ERROR("ContentDefinitionsSerializer::SerializeToAssetPack - '{}' is larger than {} bytes, the most a definition file may be",
                           content->GetSourcePath().ToView(), kMaxContentFileBytes);
            return false;
        }
        if (content->GetText().IsEmpty())
        {
            OLO_CORE_ERROR("ContentDefinitionsSerializer::SerializeToAssetPack - '{}' is empty; a content definition file needs at least "
                           "a document such as `Definitions: []`",
                           content->GetSourcePath().ToView());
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
        std::string sourcePath;
        std::string text;
        // The record must lie inside the file (checked before any length is decoded,
        // so a corrupt index entry cannot size an allocation from bytes past it), and
        // the end-of-record sum must not overflow u64, as the texture reader checks.
        const std::optional<u64> streamSize = stream.GetStreamSize();
        const bool boundsValid = streamSize && assetInfo.PackedOffset <= *streamSize &&
                                 assetInfo.PackedSize <= *streamSize - assetInfo.PackedOffset;
        const u64 recordEnd = boundsValid ? assetInfo.PackedOffset + assetInfo.PackedSize : 0;
        bool read = false;
        if (boundsValid)
        {
            stream.SetStreamPosition(assetInfo.PackedOffset);
            read = ReadPackedString(stream, recordEnd, sourcePath) && ReadPackedString(stream, recordEnd, text);
        }
        // A packed definition file is never empty (the pack copies a file that
        // loaded), so an empty path or text is a failure too.
        if (!read || sourcePath.empty() || text.empty())
        {
            OLO_CORE_ERROR("ContentDefinitionsSerializer::DeserializeFromAssetPack - asset {} could not be read from the pack "
                           "(a record past the end of the pack, a length past its record of {} bytes at {}, truncated, or empty)",
                           static_cast<u64>(assetInfo.Handle), assetInfo.PackedSize, assetInfo.PackedOffset);
            return nullptr;
        }
        auto content = Ref<ContentDefinitionsAsset>::Create(FString(sourcePath), FString(text));
        content->SetHandle(assetInfo.Handle);
        return content;
    }

    CollectedContentSources CollectContentSourcesFromAssetManager(std::span<const AssetHandle> reloadIfFile)
    {
        OLO_PROFILE_FUNCTION();
        CollectedContentSources collected;
        if (!Project::HasAssetManager())
            return collected;

        // Loose files only can be links; a packed asset is its own record.
        const bool loose = static_cast<bool>(Project::GetAssetManager().As<EditorAssetManager>());
        struct Candidate
        {
            ContentSource Source;
            std::string Identity;
        };
        std::vector<Candidate> candidates;
        for (const AssetHandle handle : AssetManager::GetAllAssetsWithType<ContentDefinitionsAsset>())
        {
            collected.Handles.Add(handle);
            // A loose definition file deleted outside the editor stays registered (the
            // file watcher ignores removals); its definitions are gone with it. One
            // whose path is no longer a readable file refuses the content: the
            // cached object would serve text the disk no longer has.
            const LooseContentFileStatus status = GetLooseContentFileStatus(handle);
            if (status.State == LooseContentFileState::Missing)
            {
                collected.RemovedFiles.Add(handle);
                continue;
            }
            if (status.State == LooseContentFileState::Unusable)
            {
                const AssetMetadata metadata = AssetManager::GetAssetMetadata(handle);
                ContentError error;
                error.File = metadata.IsValid() ? DisplayPath(metadata.FilePath) : FString(std::format("<asset {}>", static_cast<u64>(handle)));
                error.Message = FString(std::format("is registered as a content definition file but is no longer a readable file ({})",
                                                    status.Reason.ToView()));
                collected.Errors.Add(std::move(error));
                collected.UnusableFiles.Add(handle);
                continue;
            }
            if (status.State == LooseContentFileState::File && std::ranges::find(reloadIfFile, handle) != reloadIfFile.end())
                (void)AssetManager::ReloadData(handle);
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
            const AssetMetadata metadata = AssetManager::GetAssetMetadata(handle);
            // A packed record is its own record: keyed by handle, so two records that
            // share a path both reach the database (whose duplicate-ID check then
            // speaks), never one dropped as if it were a link.
            std::string identity = loose && metadata.IsValid() ? FileIdentity(Project::GetProjectDirectory() / metadata.FilePath)
                                                               : std::format("<packed asset {}>", static_cast<u64>(handle));
            candidates.push_back({ { content->GetSourcePath(), content->GetText() }, std::move(identity) });
        }

        std::ranges::sort(candidates, {}, [](const Candidate& candidate)
                          { return candidate.Source.Path.ToView(); });
        std::unordered_map<std::string, FString> kept;
        for (Candidate& candidate : candidates)
        {
            const auto [existing, inserted] = kept.try_emplace(candidate.Identity, candidate.Source.Path);
            if (!inserted)
            {
                OLO_CORE_WARN("[GameContent] '{}' is the same file on disk as '{}' (a link); its definitions are read once, from '{}'",
                              candidate.Source.Path.ToView(), existing->second.ToView(), existing->second.ToView());
                continue;
            }
            collected.Sources.Add(std::move(candidate.Source));
        }
        return collected;
    }

    FString ProjectRelativeContentPath(const std::filesystem::path& file, const std::filesystem::path& projectDirectory)
    {
        std::error_code folderEc;
        std::error_code projectEc;
        const std::filesystem::path resolvedFolder = std::filesystem::weakly_canonical(file.parent_path(), folderEc);
        const std::filesystem::path resolvedProject = std::filesystem::weakly_canonical(projectDirectory, projectEc);
        if (folderEc || projectEc)
            return DisplayPath(file.lexically_normal().lexically_relative(projectDirectory.lexically_normal()));
        return DisplayPath((resolvedFolder / file.filename()).lexically_relative(resolvedProject));
    }

    ContentDirectoryListing ListContentDirectory(const std::filesystem::path& projectDirectory, const std::filesystem::path& assetDirectory)
    {
        OLO_PROFILE_FUNCTION();
        struct Found
        {
            ContentDirectoryFile File;
            std::string Identity;
        };
        std::vector<Found> found;
        ContentDirectoryListing listing;
        std::error_code ec;
        for (auto it = std::filesystem::recursive_directory_iterator(assetDirectory, ec);
             !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
        {
            // The classifier the editor registers files with (case-insensitive), so
            // the server reads exactly the files the editor would.
            if (AssetExtensions::GetAssetTypeFromPath(it->path().string()) != AssetType::ContentDefinitions)
                continue;
            std::error_code fileEc;
            const bool isFile = it->is_regular_file(fileEc);
            if (!fileEc && !isFile)
                continue;
            ContentDirectoryFile file;
            file.Name = ProjectRelativeContentPath(it->path(), projectDirectory);
            file.FullPath = FString(it->path().generic_string());
            if (fileEc)
                file.StatusError = FString(fileEc.message());
            // A file whose status cannot be read keeps its own identity: it is
            // reported, never merged into another file.
            std::string identity = fileEc ? it->path().generic_string() : FileIdentity(it->path());
            found.push_back({ std::move(file), std::move(identity) });
        }
        if (ec)
            listing.ListError = FString(ec.message());

        std::ranges::sort(found, {}, [](const Found& entry)
                          { return entry.File.Name.ToView(); });
        std::unordered_map<std::string, FString> kept;
        for (Found& entry : found)
        {
            const auto [existing, inserted] = kept.try_emplace(entry.Identity, entry.File.Name);
            if (!inserted)
            {
                OLO_CORE_WARN("[GameContent] '{}' is the same file on disk as '{}' (a link); its definitions are read once, from '{}'",
                              entry.File.Name.ToView(), existing->second.ToView(), existing->second.ToView());
                continue;
            }
            listing.Files.Add(std::move(entry.File));
        }
        return listing;
    }

    CollectedContentSources CollectContentSourcesFromDirectory(const std::filesystem::path& projectDirectory,
                                                               const std::filesystem::path& assetDirectory)
    {
        OLO_PROFILE_FUNCTION();
        CollectedContentSources collected;
        const ContentDirectoryListing listing = ListContentDirectory(projectDirectory, assetDirectory);
        for (const ContentDirectoryFile& file : listing.Files)
        {
            if (!file.StatusError.IsEmpty())
            {
                // A definition file whose status cannot be read is not skipped: the
                // content would be built without it.
                ContentError error;
                error.File = file.Name;
                error.Message = FString(std::format("could not be checked: {}", file.StatusError.ToView()));
                collected.Errors.Add(std::move(error));
                continue;
            }
            const auto text = ReadWholeFile(std::filesystem::path(file.FullPath.ToStdString()));
            if (!text)
            {
                ContentError error;
                error.File = file.Name;
                error.Message = FString("could not be read");
                collected.Errors.Add(std::move(error));
                continue;
            }
            collected.Sources.Add({ file.Name, FString(*text) });
        }
        if (!listing.ListError.IsEmpty())
        {
            ContentError error;
            error.File = DisplayPath(assetDirectory);
            error.Message = FString(std::format("could not be listed: {}", listing.ListError.ToView()));
            collected.Errors.Add(std::move(error));
        }
        SortSources(collected.Sources);
        return collected;
    }

    LooseContentFileStatus GetLooseContentFileStatus(AssetHandle handle)
    {
        // Only loose files can change under a running manager; a packed asset has no
        // file of its own to check.
        if (!Project::HasAssetManager() || !Project::GetAssetManager().As<EditorAssetManager>())
            return {};
        const AssetMetadata metadata = AssetManager::GetAssetMetadata(handle);
        if (!metadata.IsValid())
            return {};
        std::error_code ec;
        const std::filesystem::file_status status = std::filesystem::status(Project::GetProjectDirectory() / metadata.FilePath, ec);
        if (status.type() == std::filesystem::file_type::not_found)
            return { LooseContentFileState::Missing, {} };
        if (ec)
            return { LooseContentFileState::Unusable, FString(std::format("its status could not be read: {}", ec.message())) };
        if (!std::filesystem::is_regular_file(status))
            return { LooseContentFileState::Unusable, FString("it is not a regular file") };
        return { LooseContentFileState::File, {} };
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
