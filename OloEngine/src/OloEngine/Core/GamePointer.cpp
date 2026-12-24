#include "OloEnginePCH.h"

#include "OloEngine/Core/GamePointer.h"

#include "OloEngine/Core/Log.h"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace OloEngine
{
    namespace
    {
        struct Cursor
        {
            GLFWcursor* Handle = nullptr;
            // Drawn once and refused: not tried again every frame.
            bool Failed = false;
        };

        struct PointerState
        {
            GamePointer::Painter Paint;
            TArray<Cursor> Cursors; // one per shape, made when first shown
            u32 Shown = 0;
            f32 Scale = 0.0f;
            // The window that has one of our cursors on, and which.
            GLFWwindow* Window = nullptr;
            GLFWcursor* Applied = nullptr;
        };

        PointerState& State()
        {
            static PointerState s_State;
            return s_State;
        }

        void DropCursors(PointerState& state)
        {
            for (auto& cursor : state.Cursors)
            {
                // GLFW gives a window that shows it the default pointer back.
                if (cursor.Handle)
                    ::glfwDestroyCursor(cursor.Handle);
                cursor = {};
            }
            state.Applied = nullptr;
            state.Window = nullptr;
        }

        [[nodiscard]] Cursor MakeCursor(const PointerState& state, const u32 shape)
        {
            PointerPicture picture = state.Paint(shape, state.Scale);
            if (!picture.IsUsable())
            {
                OLO_CORE_ERROR("[GamePointer] Shape {} has no usable picture at {:.2f}x; the system's pointer shows instead", shape, state.Scale);
                return { nullptr, true };
            }
            const GLFWimage image{ static_cast<int>(picture.Width), static_cast<int>(picture.Height), picture.Pixels.GetData() };
            GLFWcursor* handle = ::glfwCreateCursor(&image, picture.HotSpot.x, picture.HotSpot.y);
            if (!handle)
            {
                OLO_CORE_ERROR("[GamePointer] The system refused shape {} at {}x{}; its own pointer shows instead", shape, picture.Width, picture.Height);
                return { nullptr, true };
            }
            return { handle, false };
        }
    } // namespace

    bool PointerPicture::IsUsable() const
    {
        return Width > 0 && Height > 0 && Width <= 1024 && Height <= 1024 && HotSpot.x >= 0 && HotSpot.y >= 0 &&
               HotSpot.x < static_cast<i32>(Width) && HotSpot.y < static_cast<i32>(Height) &&
               static_cast<u64>(Pixels.Num()) == static_cast<u64>(Width) * Height * 4u;
    }

    void GamePointer::SetPictures(const u32 shapes, Painter paint)
    {
        auto& state = State();
        DropCursors(state);
        state.Cursors.Reset();
        state.Paint = shapes > 0 ? std::move(paint) : Painter{};
        if (state.Paint)
            state.Cursors.SetNum(static_cast<i32>(shapes));
    }

    void GamePointer::Clear()
    {
        SetPictures(0, {});
        State().Shown = 0;
    }

    bool GamePointer::HasPictures()
    {
        return static_cast<bool>(State().Paint);
    }

    void GamePointer::Show(const u32 shape)
    {
        State().Shown = shape;
    }

    u32 GamePointer::GetShown()
    {
        const auto& state = State();
        return state.Shown < static_cast<u32>(state.Cursors.Num()) ? state.Shown : 0;
    }

    f32 GamePointer::ScaleFor(const f32 contentScale)
    {
        if (!std::isfinite(contentScale))
            return kLeastScale;
        return std::clamp(std::round(contentScale * 4.0f) / 4.0f, kLeastScale, kLargestScale);
    }

    void GamePointer::Apply(void* nativeWindow, const bool overGame)
    {
        auto& state = State();
        auto* window = static_cast<GLFWwindow*>(nativeWindow);
        if (!window || !overGame || !state.Paint)
        {
            // Whoever owns the pointer now sets its own.
            if (state.Applied && state.Window)
                ::glfwSetCursor(state.Window, nullptr);
            state.Applied = nullptr;
            state.Window = nullptr;
            return;
        }

        f32 scaleX = 1.0f;
        f32 scaleY = 1.0f;
        ::glfwGetWindowContentScale(window, &scaleX, &scaleY);
        if (const f32 scale = ScaleFor(std::max(scaleX, scaleY)); std::abs(scale - state.Scale) > 0.01f)
        {
            // Another monitor, or its scaling changed.
            DropCursors(state);
            state.Scale = scale;
        }

        const u32 shape = GetShown();
        auto& cursor = state.Cursors[static_cast<i32>(shape)];
        if (!cursor.Handle && !cursor.Failed)
            cursor = MakeCursor(state, shape);
        if (cursor.Handle == state.Applied && window == state.Window)
            return;
        ::glfwSetCursor(window, cursor.Handle);
        state.Applied = cursor.Handle;
        state.Window = window;
    }
} // namespace OloEngine
