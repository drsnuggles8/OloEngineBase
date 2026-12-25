#pragma once

// KESTREL's mouse pointers (#2205): five shapes in the colours and the cut of the player's theme,
// drawn from outlines at whatever size the screen's scaling asks for. The engine makes system
// cursors of them (OloEngine/Core/GamePointer.h). What each says to the player:
// OloEditor/KestrelProject/docs/experience/camera-and-pointer.md.

#include "Kestrel/Playtest/MenuTheme.h"

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/GamePointer.h"

namespace Kestrel::Pointers
{
    // Kestrel.PointerShape (PointerShape.cs), by the same numbers.
    enum class Shape : u8
    {
        Select,
        Build,
        NotAllowed,
        Drag, // the ground moves with the pointer
        Turn,
    };
    inline constexpr u32 kShapes = 5;
    // Pixels each way at 100 % scaling.
    inline constexpr u32 kSize = 32;

    [[nodiscard]] OloEngine::PointerPicture Paint(const Menu::Theme& theme, Shape shape, f32 scale);

    // Show the pointers of `theme`; does nothing while they are shown already.
    void Follow(const Menu::Theme& theme);
    // Back to the system's pointer.
    void Clear();
} // namespace Kestrel::Pointers
