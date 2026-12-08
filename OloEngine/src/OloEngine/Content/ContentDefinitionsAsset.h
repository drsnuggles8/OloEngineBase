#pragma once

// A content definition file (`.olocontent`, issue #1843) as an AssetManager asset,
// so definitions ride the same paths as every other asset (ADR 0006): the editor
// registers and hot-reloads them, the asset pack carries them into a cooked build,
// and OloRuntime / OloServer read them from either.
//
// The asset is the file's text and the path it was registered under, nothing
// more. It is not parsed on load: definitions reference each other across files,
// so they are checked together by ContentDatabase::Build, which names the file in
// every message. The same text reaches Build loose or cooked, so the two give the
// same database and the same fingerprint.

#include "OloEngine/Asset/Asset.h"
#include "OloEngine/Asset/AssetSerializer.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Content/ContentDatabase.h"

#include <filesystem>
#include <optional>
#include <span>
#include <string>

namespace OloEngine
{
    class ContentDefinitionsAsset : public Asset
    {
      public:
        ContentDefinitionsAsset() = default;
        ContentDefinitionsAsset(FString sourcePath, FString text)
            : m_SourcePath(std::move(sourcePath)), m_Text(std::move(text))
        {
        }

        static AssetType GetStaticType()
        {
            return AssetType::ContentDefinitions;
        }
        AssetType GetAssetType() const override
        {
            return GetStaticType();
        }

        // Project-relative, with forward slashes: what messages and the pack call it.
        [[nodiscard]] const FString& GetSourcePath() const
        {
            return m_SourcePath;
        }
        [[nodiscard]] const FString& GetText() const
        {
            return m_Text;
        }

      private:
        FString m_SourcePath;
        FString m_Text;
    };

    // Loads the file's text as it is; writes it back unchanged. In the pack: the
    // source path, then the text, each length-prefixed.
    class ContentDefinitionsSerializer : public AssetSerializer
    {
      public:
        [[nodiscard]] bool Serialize(const AssetMetadata& metadata, const Ref<Asset>& asset) const override;
        [[nodiscard]] bool TryLoadData(const AssetMetadata& metadata, Ref<Asset>& asset) const override;

        [[nodiscard]] bool SerializeToAssetPack(AssetHandle handle, FileStreamWriter& stream, AssetSerializationInfo& outInfo) const override;
        Ref<Asset> DeserializeFromAssetPack(FileStreamReader& stream, const AssetPackFile::AssetInfo& assetInfo) const override;
        [[nodiscard]] bool CanDeserializeFromAssetPackOffThread() const override
        {
            return true; // CPU-only text
        }
    };

    // Every content definition asset the active AssetManager knows, loaded, as
    // ContentDatabase::Build's input, ordered by source path. An asset that is
    // registered but cannot be loaded is an error naming its path: content is
    // never built from a silently shorter list. Two loose assets that are one file
    // on disk (a symlink beside its target) are read once, under the name that
    // sorts first, as the directory reader does. Game thread (it loads assets).
    struct CollectedContentSources
    {
        TArray<ContentSource> Sources;
        TArray<ContentError> Errors;
        // Registered loose definition assets left out because their file was gone
        // from disk when the collector looked (GetLooseContentFileStatus: Missing).
        TArray<AssetHandle> RemovedFiles;
        // Registered loose definition assets whose path was no longer a readable
        // regular file (Unusable); each is also an error in Errors.
        TArray<AssetHandle> UnusableFiles;
        // Every definition asset the collector looked at (read, removed or failed):
        // the set the content was built from.
        TArray<AssetHandle> Handles;
    };
    // `reloadIfFile`: loose definition assets an earlier build saw missing or
    // unusable. When the collector finds one of them a regular file again it
    // reloads it before reading, so the object the manager cached before the file
    // went away is never read in its place. The decision is the collector's own
    // observation, taken when it reads, so a file that returns at any moment
    // before then is reloaded.
    [[nodiscard]] CollectedContentSources CollectContentSourcesFromAssetManager(std::span<const AssetHandle> reloadIfFile = {});

    // One definition file found under the asset directory.
    struct ContentDirectoryFile
    {
        FString Name;        // project-relative, as the asset manager names a loose file
        FString FullPath;    // where to read it
        FString StatusError; // non-empty: its status could not be read (the file is not skipped)
    };

    template<>
    struct TIsTriviallyRelocatable<ContentDirectoryFile>
    {
        static constexpr bool Value =
            TIsTriviallyRelocatable_V<decltype(ContentDirectoryFile::Name)> &&
            TIsTriviallyRelocatable_V<decltype(ContentDirectoryFile::FullPath)> &&
            TIsTriviallyRelocatable_V<decltype(ContentDirectoryFile::StatusError)>;
    };

    // The definition files under `assetDirectory`, by name, each distinct file once:
    // a symlink to a file already listed (or the other way round) is listed once,
    // under the name that sorts first. Both the directory reader and the host's
    // directory rebuild key use it, so they agree on which files count.
    struct ContentDirectoryListing
    {
        TArray<ContentDirectoryFile> Files;
        FString ListError; // non-empty: the directory could not be listed to the end
    };
    [[nodiscard]] ContentDirectoryListing ListContentDirectory(const std::filesystem::path& projectDirectory,
                                                               const std::filesystem::path& assetDirectory);

    // Every `.olocontent` file under `assetDirectory`, read straight from disk and
    // named relative to `projectDirectory`: the same text and names the asset
    // manager gives for loose files. For a process that runs without an asset
    // manager (the headless OloServer, which must not load GPU assets).
    [[nodiscard]] CollectedContentSources CollectContentSourcesFromDirectory(const std::filesystem::path& projectDirectory,
                                                                             const std::filesystem::path& assetDirectory);

    // `file`'s path relative to `projectDirectory`, with forward slashes. Its folder
    // and the project directory are resolved first (weakly_canonical), because one
    // folder can be spelled two ways: the project directory as the project was
    // opened, its asset directory as the project file resolved it (a Windows 8.3
    // short name against the long name, or `dir/sub/..` against `dir`). A purely
    // textual relative path between two spellings climbs out with `../` instead of
    // naming the file. The file name itself is kept, so a symlink keeps its name.
    [[nodiscard]] FString ProjectRelativeContentPath(const std::filesystem::path& file, const std::filesystem::path& projectDirectory);

    // Orders sources by path, as both collectors return them.
    void SortSources(TArray<ContentSource>& sources);

    // The largest definition file, loose or packed, in bytes. Definition files are
    // hand-written text far below it; the bound keeps every accepted text within
    // what FString holds (a signed 32-bit length), which silently emptied or cut a
    // longer one. A larger file is refused as unreadable, and is never cooked.
    inline constexpr u64 kMaxContentFileBytes = 16ull * 1024 * 1024;

    // A definition file's whole text, or nothing: it reads to the end and fails on
    // a short read, a stream error or a file over kMaxContentFileBytes, so a prefix
    // is never taken for the source.
    [[nodiscard]] std::optional<std::string> ReadContentFile(const std::filesystem::path& path);

    // What a registered definition asset's loose file is on disk now. The collector
    // and the host's rebuild key both use it, so they agree: a missing file's
    // definitions are gone (left out, the handle stays registered, since the
    // editor's file watcher ignores removals); a path that is no longer a readable
    // regular file (a directory now, or a status error) refuses the content by name
    // instead of serving the cached object.
    enum class LooseContentFileState : u8
    {
        Packed,   // not a loose file (a runtime manager's packed asset)
        File,     // a regular file
        Missing,  // deleted from disk
        Unusable, // a directory or something else, or its status could not be read
    };
    struct LooseContentFileStatus
    {
        LooseContentFileState State = LooseContentFileState::Packed;
        FString Reason; // for Unusable
    };
    [[nodiscard]] LooseContentFileStatus GetLooseContentFileStatus(AssetHandle handle);
} // namespace OloEngine
