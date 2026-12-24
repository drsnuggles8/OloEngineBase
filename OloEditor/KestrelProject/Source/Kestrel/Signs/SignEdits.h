#pragma once

// Moving and removing signs (#2186). The game puts every sign up by itself; a player who
// wants one elsewhere sends Kestrel.EditSign, as the build mode's sign tool does.

#include "Kestrel/Signs/KestrelSignEditsComponent.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <span>
#include <string_view>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::Signs
{
    inline constexpr std::string_view kEditCommand = "Kestrel.EditSign";

    enum class EditAction : u32
    {
        Move,       // Sign to X, Z
        Remove,     // Sign
        RestoreAll, // every sign back to where the game puts it; Sign, X and Z are zero
    };

    struct SignCommand
    {
        u64 Sign = 0;
        i32 X = 0; // world centimetres
        i32 Z = 0;
        u32 Action = 0; // EditAction
        u32 Reserved = 0;
    };
    static_assert(sizeof(SignCommand) == 24);

    [[nodiscard]] std::span<const Edit> EditsOf(const OloEngine::Scene& scene);
    // 0 without an edit.
    [[nodiscard]] u64 EditRevision(const OloEngine::Scene& scene);

    void RegisterEdits(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::Signs
