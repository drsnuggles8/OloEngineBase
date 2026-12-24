#pragma once

#include <filesystem>
#include <string_view>

namespace Kestrel::Menu
{
    // The path of a picture in the project's Assets/Menu/: in a package beside the game, or in the
    // repository. Works before a project is open, for the first loading screen. Empty when it is in
    // neither.
    [[nodiscard]] std::filesystem::path MenuFile(std::string_view name);
} // namespace Kestrel::Menu
