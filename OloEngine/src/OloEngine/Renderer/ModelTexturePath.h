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
        std::error_code ec;
        const std::filesystem::path base = std::filesystem::weakly_canonical(root, ec);
        if (ec)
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
        std::error_code ec;
        const std::filesystem::path resolved = std::filesystem::weakly_canonical(modelDirectory / reference, ec);
        if (ec)
        {
            reason = "texture path cannot be resolved: " + ec.message();
            return std::nullopt;
        }
        if (IsInside(resolved, modelDirectory) || IsInside(resolved, projectAssets))
            return resolved;
        reason = "texture path outside the model's folder" + (projectAssets.empty() ? std::string() : " and " + projectAssets.generic_string());
        return std::nullopt;
    }
} // namespace OloEngine::ModelTexturePath
