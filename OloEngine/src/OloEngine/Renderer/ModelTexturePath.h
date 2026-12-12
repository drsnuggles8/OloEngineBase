#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace OloEngine::ModelTexturePath
{
    // Where a model file's texture reference may point, for Model and AnimatedModel (#1930).
    //
    // A relative reference is resolved against the model's directory. It is accepted when the
    // lexically normalised result stays inside `root`: the active project's asset directory when
    // there is one, so models can share a material library elsewhere in the project
    // ("../../../Materials/Library/LarchBoardsColor.png"), and the model's own directory when
    // there is not, which is the rule every model had before. Containment is decided on the
    // FINAL path, never by looking for ".." components: "a/../../x" escapes although its first
    // component does not. An absolute reference is always refused.
    //
    // Returns the resolved path, or nullopt with `reason` set.
    [[nodiscard]] inline std::optional<std::filesystem::path> Resolve(const std::filesystem::path& modelDirectory,
                                                                      const std::filesystem::path& reference,
                                                                      const std::filesystem::path& root, std::string& reason)
    {
        if (reference.is_absolute() || reference.has_root_name() || reference.has_root_directory())
        {
            reason = "absolute texture path";
            return std::nullopt;
        }
        // Absolute (against the working directory) before comparing: the model directory and
        // the root may arrive one relative, one absolute.
        std::error_code resolvedError;
        std::error_code baseError;
        const std::filesystem::path resolved = std::filesystem::absolute(modelDirectory / reference, resolvedError).lexically_normal();
        const std::filesystem::path base = std::filesystem::absolute(root, baseError).lexically_normal();
        if (resolvedError || baseError)
        {
            reason = "texture path cannot be made absolute: " + (resolvedError ? resolvedError : baseError).message();
            return std::nullopt;
        }
        const std::filesystem::path relative = resolved.lexically_relative(base);
        if (relative.empty() || *relative.begin() == "..")
        {
            reason = "texture path outside " + base.generic_string();
            return std::nullopt;
        }
        return resolved;
    }
} // namespace OloEngine::ModelTexturePath
