// OLO_TEST_LAYER: unit

// A pointer the game hid stays hidden (#2183). ImGui's GLFW backend, the real one, against an
// invisible window: every NewFrame of it shows the pointer again unless ImGuiLayer told it that
// the pointer is hidden on purpose. The picture mode's recording had an arrow in it.

#include "OloEnginePCH.h"

#include "OloEngine/ImGui/ImGuiLayer.h"

#include <gtest/gtest.h>
#include <imgui.h>
#include <backends/imgui_impl_glfw.h>

#include <GLFW/glfw3.h>

namespace OloEngine::Tests
{
    namespace
    {
        // An invisible window with ImGui's GLFW backend on it, in a context of its own.
        struct InvisibleWindow
        {
            GLFWwindow* Window = nullptr;
            ImGuiContext* Before = ImGui::GetCurrentContext();
            ImGuiContext* Context = nullptr;

            InvisibleWindow()
            {
                if (::glfwInit() != GLFW_TRUE)
                    return;
                ::glfwDefaultWindowHints();
                ::glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
                ::glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
                Window = ::glfwCreateWindow(64, 64, "OloEngine-ImGuiPointerTest", nullptr, nullptr);
                // The hints are the process's: a later test makes a GL window with them.
                ::glfwDefaultWindowHints();
                if (!Window)
                    return;
                Context = ImGui::CreateContext();
                ImGui::SetCurrentContext(Context);
                ::ImGui_ImplGlfw_InitForOther(Window, /*install_callbacks=*/false);
            }
            ~InvisibleWindow()
            {
                if (Context)
                {
                    ::ImGui_ImplGlfw_Shutdown();
                    ImGui::DestroyContext(Context);
                }
                ImGui::SetCurrentContext(Before);
                if (Window)
                    ::glfwDestroyWindow(Window);
            }
            InvisibleWindow(const InvisibleWindow&) = delete;
            InvisibleWindow& operator=(const InvisibleWindow&) = delete;
        };
    } // namespace

    TEST(ImGuiPointer, AHiddenPointerStaysHiddenAndAShownOneIsImGuisAgain)
    {
        const InvisibleWindow window;
        if (!window.Window)
            GTEST_SKIP() << "no window system here";
        const auto afterAFrame = [&window](const bool hidden)
        {
            ImGuiLayer::SetPointerHidden(hidden);
            ::ImGui_ImplGlfw_NewFrame();
            return ::glfwGetInputMode(window.Window, GLFW_CURSOR);
        };
        ::glfwSetInputMode(window.Window, GLFW_CURSOR, GLFW_CURSOR_HIDDEN);
        EXPECT_EQ(afterAFrame(true), GLFW_CURSOR_HIDDEN);
        EXPECT_EQ(afterAFrame(true), GLFW_CURSOR_HIDDEN) << "in every frame, not only the first";
        // The control: left to itself the backend shows it.
        EXPECT_EQ(afterAFrame(false), GLFW_CURSOR_NORMAL);
    }
} // namespace OloEngine::Tests
