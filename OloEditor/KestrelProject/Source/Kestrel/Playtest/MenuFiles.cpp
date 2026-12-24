#include "OloEnginePCH.h"

#include "Kestrel/Playtest/MenuFiles.h"

#include "OloEngine/Project/Project.h"

#include <array>
#include <system_error>

namespace Kestrel::Menu
{
    using namespace OloEngine;

    std::filesystem::path MenuFile(const std::string_view name)
    {
        const auto relative = std::filesystem::path("Assets") / "Menu" / name;
        // The package runs in its own folder; the runtime from the repository runs in OloEditor/, and
        // the tests in the repository's root.
        std::array<std::filesystem::path, 4> places{ relative, "KestrelProject" / relative, "OloEditor" / ("KestrelProject" / relative), {} };
        if (Project::GetActive())
            places.back() = Project::GetAssetDirectory() / "Menu" / name;
        for (const auto& place : places)
        {
            std::error_code ec;
            if (!place.empty() && std::filesystem::is_regular_file(place, ec) && !ec)
                return place;
        }
        return {};
    }
} // namespace Kestrel::Menu
