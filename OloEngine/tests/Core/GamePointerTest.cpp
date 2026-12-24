// OLO_TEST_LAYER: unit
//
// Guards the game's own mouse pointer (issue #2205): GamePointer's shapes and scaling, and the
// agreement with ImGui, whose GLFW backend otherwise puts its own pointer on in every frame. The
// window is invisible; what the pictures look like is the game's (KESTREL: KestrelPointerTest.cpp).

#include "OloEnginePCH.h"

#include "OloEngine/Core/GamePointer.h"
#include "OloEngine/ImGui/ImGuiLayer.h"

#include <gtest/gtest.h>
#include <imgui.h>
#include <backends/imgui_impl_glfw.h>

#include <GLFW/glfw3.h>

#include <algorithm>
#include <limits>
#include <utility>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        // The pointer is the process's: every case ends with the system's.
        class GamePointerTest : public ::testing::Test
        {
          protected:
            void TearDown() override
            {
                GamePointer::Clear();
            }

            [[nodiscard]] static PointerPicture Square(const f32 scale)
            {
                PointerPicture picture;
                picture.Width = picture.Height = static_cast<u32>(32.0f * scale);
                picture.HotSpot = { 1, 2 };
                picture.Pixels.Init(255, static_cast<i32>(picture.Width * picture.Height * 4));
                return picture;
            }
        };

        // An invisible window with ImGui's GLFW backend on it, in a context of its own.
        struct InvisibleWindow
        {
            ImGuiContext* Before = ImGui::GetCurrentContext();
            GLFWwindow* Window = nullptr;
            ImGuiContext* Context = nullptr;

            InvisibleWindow()
            {
                if (::glfwInit() != GLFW_TRUE)
                    return;
                ::glfwDefaultWindowHints();
                ::glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
                ::glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
                Window = ::glfwCreateWindow(64, 64, "OloEngine-GamePointerTest", nullptr, nullptr);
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

    TEST_F(GamePointerTest, AnUnknownShapeIsTheFirstAndClearGivesTheSystemsBack)
    {
        EXPECT_FALSE(GamePointer::HasPictures());
        GamePointer::Show(3);
        EXPECT_EQ(GamePointer::GetShown(), 0u) << "nothing to show yet";
        GamePointer::SetPictures(5, [](u32, const f32 scale)
                                 { return Square(scale); });
        EXPECT_TRUE(GamePointer::HasPictures());
        EXPECT_EQ(GamePointer::GetShown(), 3u) << "asked for before the pictures came";
        GamePointer::Show(5);
        EXPECT_EQ(GamePointer::GetShown(), 0u);
        GamePointer::Clear();
        EXPECT_FALSE(GamePointer::HasPictures());
    }

    TEST_F(GamePointerTest, AScreensScalingIsAQuarterStepWithinTheLimits)
    {
        for (const f32 scale : { 1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 3.0f })
            EXPECT_FLOAT_EQ(GamePointer::ScaleFor(scale), scale);
        EXPECT_FLOAT_EQ(GamePointer::ScaleFor(1.3f), 1.25f);
        EXPECT_FLOAT_EQ(GamePointer::ScaleFor(0.5f), 1.0f);
        EXPECT_FLOAT_EQ(GamePointer::ScaleFor(9.0f), GamePointer::kLargestScale);
        EXPECT_FLOAT_EQ(GamePointer::ScaleFor(std::numeric_limits<f32>::quiet_NaN()), 1.0f);
    }

    TEST_F(GamePointerTest, APictureHasAllItsPixelsAndPointsInsideItself)
    {
        EXPECT_TRUE(Square(1.0f).IsUsable());
        EXPECT_FALSE(PointerPicture{}.IsUsable());
        auto picture = Square(1.0f);
        picture.HotSpot.x = 32;
        EXPECT_FALSE(picture.IsUsable());
        picture = Square(1.0f);
        picture.Pixels.Pop();
        EXPECT_FALSE(picture.IsUsable());
    }

    TEST_F(GamePointerTest, EachShapeIsDrawnOnceForTheWindowsScaling)
    {
        const InvisibleWindow window;
        if (!window.Window)
            GTEST_SKIP() << "no window system here";
        std::vector<std::pair<u32, f32>> drawn;
        const auto paint = [&drawn](const u32 shape, const f32 scale)
        {
            drawn.emplace_back(shape, scale);
            return shape == 2 ? PointerPicture{} : Square(scale);
        };
        GamePointer::SetPictures(3, paint);
        f32 x = 1.0f;
        f32 y = 1.0f;
        ::glfwGetWindowContentScale(window.Window, &x, &y);
        for (u32 frame = 0; frame < 3; ++frame)
        {
            for (const u32 shape : { 0u, 1u, 2u })
            {
                GamePointer::Show(shape);
                GamePointer::Apply(window.Window, /*overGame=*/true);
            }
            GamePointer::Apply(window.Window, /*overGame=*/false);
        }
        ASSERT_EQ(drawn.size(), 3u) << "a shape without a usable picture is not tried every frame either";
        for (u32 shape = 0; shape < 3; ++shape)
        {
            EXPECT_EQ(drawn[shape].first, shape);
            EXPECT_FLOAT_EQ(drawn[shape].second, GamePointer::ScaleFor(std::max(x, y)));
        }
        // Another theme.
        GamePointer::SetPictures(3, paint);
        GamePointer::Show(0);
        GamePointer::Apply(window.Window, true);
        EXPECT_EQ(drawn.size(), 4u);
    }

    TEST_F(GamePointerTest, ImGuiLeavesThePointerToTheGameOnlyWhenTold)
    {
        const InvisibleWindow window;
        if (!window.Window)
            GTEST_SKIP() << "no window system here";
        const auto afterAFrame = [&window](const bool leave)
        {
            ImGuiLayer::LeavePointerToGame(leave);
            ::ImGui_ImplGlfw_NewFrame();
            return ::glfwGetInputMode(window.Window, GLFW_CURSOR);
        };
        ::glfwSetInputMode(window.Window, GLFW_CURSOR, GLFW_CURSOR_HIDDEN);
        EXPECT_EQ(afterAFrame(true), GLFW_CURSOR_HIDDEN);
        EXPECT_EQ(afterAFrame(true), GLFW_CURSOR_HIDDEN) << "in every frame, not only the first";
        // The control: left to itself the backend takes the pointer back.
        EXPECT_EQ(afterAFrame(false), GLFW_CURSOR_NORMAL);
    }
} // namespace OloEngine::Tests
