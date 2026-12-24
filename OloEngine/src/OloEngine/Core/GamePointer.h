#pragma once

// The game's own mouse pointer (issue #2205): a SYSTEM cursor made from the game's pictures. The
// operating system draws it, so it never lags behind the hand however long a frame takes, and it
// hides and locks with Input::SetCursorMode like the ordinary one.
//
// The game registers how many shapes it has and a function that draws one at a given scale; a
// window on a monitor with 150 % scaling asks for a picture 1.5 times as large, so a pointer drawn
// from shapes is sharp on every monitor. Scripts and menus then only say which shape to show.
//
// ImGuiLayer applies it once a frame. Over an ImGui window (every panel of the editor, a runtime's
// ImGui form) ImGui keeps its own pointer. Game thread only.

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <functional>
#include <glm/glm.hpp>

namespace OloEngine
{
    struct PointerPicture
    {
        u32 Width = 0;
        u32 Height = 0;
        // The pixel that points, from the top left.
        glm::ivec2 HotSpot{ 0 };
        // Width * Height RGBA pixels of 8 bits, rows from the top, alpha not multiplied in.
        TArray<u8> Pixels;

        [[nodiscard]] bool IsUsable() const;
    };

    class GamePointer
    {
      public:
        // Draws shape `shape` for a display scaling of `scale` (1 is 100 %).
        using Painter = std::function<PointerPicture(u32 shape, f32 scale)>;

        // The scalings a pointer is drawn for; a monitor outside them gets the nearest.
        static constexpr f32 kLeastScale = 1.0f;
        static constexpr f32 kLargestScale = 4.0f;

        // Use the game's pointers, shapes 0 to `shapes` - 1; replaces earlier ones (another theme).
        // Shape 0 shows until Show is called, and for a number the game has no shape for.
        static void SetPictures(u32 shapes, Painter paint);
        // Back to the system's pointer.
        static void Clear();
        [[nodiscard]] static bool HasPictures();

        static void Show(u32 shape);
        [[nodiscard]] static u32 GetShown();

        // A monitor's scaling as a pointer is drawn for it: in steps of a quarter, within the limits.
        [[nodiscard]] static f32 ScaleFor(f32 contentScale);

        // Once a frame, for the window's native handle (a GLFWwindow). `overGame` is false while
        // something else owns the pointer; the next true puts the game's back.
        static void Apply(void* nativeWindow, bool overGame);
    };
} // namespace OloEngine
