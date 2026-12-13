#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <system_error>

namespace OloEngine::ModelTexturePath
{
    // Where a model file's texture reference may point, for Model and AnimatedModel (#1930).
    //
    // A relative reference is resolved against the model's directory and accepted when the result
    // stays inside that directory (the rule every model had before) or inside `projectAssets`, the
    // active project's asset directory, so models can share a material library elsewhere in the
    // project ("../../../Materials/Library/LarchBoardsColor.png"). Pass an empty `projectAssets`
    // with no project. Containment is decided on the final, canonical path (weakly_canonical: a
    // different spelling or case of the same directory is the same directory, and "a/../../x"
    // escapes although its first component does not). An absolute reference is always refused.
    //
    // Returns the resolved path, or nullopt with `reason` set.
    [[nodiscard]] inline bool IsInside(const std::filesystem::path& path, const std::filesystem::path& root)
    {
        if (root.empty())
            return false;
        std::error_code absoluteError;
        std::error_code canonicalError;
        const std::filesystem::path base =
            std::filesystem::weakly_canonical(std::filesystem::absolute(root, absoluteError), canonicalError);
        if (absoluteError || canonicalError)
            return false;
        const std::filesystem::path relative = path.lexically_relative(base);
        return !relative.empty() && *relative.begin() != "..";
    }

    [[nodiscard]] inline std::optional<std::filesystem::path> Resolve(const std::filesystem::path& modelDirectory,
                                                                      const std::filesystem::path& reference,
                                                                      const std::filesystem::path& projectAssets, std::string& reason)
    {
        if (reference.is_absolute() || reference.has_root_name() || reference.has_root_directory())
        {
            reason = "absolute texture path";
            return std::nullopt;
        }
        // A model opened by bare file name has an empty directory: its folder is the working one.
        std::error_code folderError;
        std::error_code resolveError;
        const std::filesystem::path folder =
            modelDirectory.empty() ? std::filesystem::current_path(folderError) : std::filesystem::absolute(modelDirectory, folderError);
        const std::filesystem::path resolved = std::filesystem::weakly_canonical(folder / reference, resolveError);
        if (folderError || resolveError)
        {
            reason = "texture path cannot be resolved: " + (folderError ? folderError : resolveError).message();
            return std::nullopt;
        }
        if (IsInside(resolved, folder) || IsInside(resolved, projectAssets))
            return resolved;
        reason = "texture path outside the model's folder" + (projectAssets.empty() ? std::string() : " and " + projectAssets.generic_string());
        return std::nullopt;
    }
} // namespace OloEngine::ModelTexturePath
