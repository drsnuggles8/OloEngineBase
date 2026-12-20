#include "OloEnginePCH.h"
#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/LaunchTimeline.h"
#include "OloEngine/Events/ApplicationEvent.h"
#include "OloEngine/Events/MouseEvent.h"
#include "OloEngine/Events/KeyEvent.h"
#include "OloEngine/Renderer/Renderer.h"
#include "Platform/OpenGL/OpenGLContext.h"
#include "Platform/Windows/WindowsWindow.h"

#define GLFW_EXPOSE_NATIVE_WIN32
#include <exception>
#include <GLFW/glfw3native.h>
#include <dwmapi.h>
#include <commctrl.h>
#include "OloEngine/Core/LaunchProgress.h"

#pragma comment(lib, "Comctl32.lib")

#include <stdexcept>

namespace OloEngine
{

    f32 Window::s_HighDPIScaleFactor = 1.0f;

    static u8 s_GLFWWindowCount = 0;

    namespace
    {
        // Paint GLFW's own HWND until the first graphics present. The subclass
        // does not own the window or replace GLFW's input or close handling.
        LRESULT CALLBACK PaintStartup(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR data)
        {
            if (message == WM_NCDESTROY)
                ::RemoveWindowSubclass(hwnd, PaintStartup, id);
            if (message != WM_PAINT)
                return ::DefSubclassProc(hwnd, message, wParam, lParam);

            PAINTSTRUCT paint{};
            const HDC dc = ::BeginPaint(hwnd, &paint);
            RECT client{};
            ::GetClientRect(hwnd, &client);
            const auto background = ::CreateSolidBrush(RGB(10, 17, 25));
            ::FillRect(dc, &client, background);
            ::DeleteObject(background);
            const int centre = client.bottom / 2;
            if (const auto icon = ::LoadIconW(::GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1)))
                ::DrawIconEx(dc, (client.right - 48) / 2, centre - 80, icon, 48, 48, 0, nullptr, DI_NORMAL);
            ::SetBkMode(dc, TRANSPARENT);
            ::SetTextColor(dc, RGB(240, 245, 250));
            const auto font = ::CreateFontW(-30, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
            const auto previous = ::SelectObject(dc, font);
            WCHAR title[256]{};
            ::GetWindowTextW(hwnd, title, 256);
            client.top = centre - 20;
            ::DrawTextW(dc, title, -1, &client, DT_CENTER | DT_SINGLELINE | DT_NOPREFIX);
            ::SelectObject(dc, previous);
            ::DeleteObject(font);
            ::SetTextColor(dc, RGB(86, 180, 233));
            client.top = centre + 28;
            ::DrawTextW(dc, L"Starting graphics", -1, &client, DT_CENTER | DT_SINGLELINE);
            ::EndPaint(hwnd, &paint);
            auto& painted = *reinterpret_cast<bool*>(data);
            if (!std::exchange(painted, true))
                LaunchTimeline::Mark("window_painted");
            return 0;
        }
    } // namespace

    static void GLFWErrorCallback(int error, const char* description)
    {
        OLO_CORE_ERROR("GLFW Error ({0}): {1}", error, description);
    }

    WindowsWindow::WindowsWindow(const WindowProps& props)
    {
        OLO_PROFILE_FUNCTION();

        Init(props);
    }

    WindowsWindow::~WindowsWindow()
    {
        OLO_PROFILE_FUNCTION();

        Shutdown();
    }

    void WindowsWindow::Init(const WindowProps& props)
    {
        OLO_PROFILE_FUNCTION();

        m_Data.Title = props.Title;
        m_Data.Width = props.Width;
        m_Data.Height = props.Height;

        OLO_CORE_INFO("Creating window {0}, ({1}, {2})", props.Title, props.Width, props.Height);

        if (0 == s_GLFWWindowCount)
        {
            OLO_PROFILE_SCOPE("glfwInit");

            const int success = GLFWAPI::glfwInit();
            OLO_CORE_ASSERT(success, "Could not initialize GLFW!");
            GLFWAPI::glfwSetErrorCallback(GLFWErrorCallback);
        }

        {
            OLO_PROFILE_SCOPE("glfwCreateWindow");

            GLFWmonitor* monitor = GLFWAPI::glfwGetPrimaryMonitor();
            f32 xscale{};
            f32 yscale{};
            GLFWAPI::glfwGetMonitorContentScale(monitor, &xscale, &yscale);

            if ((xscale > 1.0f) || (yscale > 1.0f))
            {
                s_HighDPIScaleFactor = yscale;
                GLFWAPI::glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);
            }

            // GLFW's client-API default is GLFW_OPENGL_API (it creates a GL context
            // with the window). Vulkan presents through a swapchain instead, so the
            // window must opt out BEFORE glfwCreateWindow — this read is why
            // RendererAPI::SetAPI must run before Window::Create (ADR 0011 §2).
            if (Renderer::GetAPI() == RendererAPI::API::Vulkan)
            {
                GLFWAPI::glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
            }
#if defined(OLO_DEBUG)
            if (Renderer::GetAPI() == RendererAPI::API::OpenGL)
            {
                glfwWindowHint(GLFW_OPENGL_DEBUG_CONTEXT, GLFW_TRUE);
            }
#endif

            // A window that starts fullscreen is created hidden and shown once it has its mode,
            // so the player never sees it flash up windowed first (#1759).
            const bool startsWindowed = props.Mode == WindowMode::Windowed;
            if (!startsWindowed || !props.Visible)
                GLFWAPI::glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
            m_Window = GLFWAPI::glfwCreateWindow(static_cast<int>(props.Width), static_cast<int>(props.Height), m_Data.Title.c_str(), nullptr, nullptr);
            if (!startsWindowed || !props.Visible)
                GLFWAPI::glfwWindowHint(GLFW_VISIBLE, GLFW_TRUE);
            if (!m_Window)
            {
                if (0 == s_GLFWWindowCount)
                {
                    GLFWAPI::glfwTerminate();
                }
                throw std::runtime_error("glfwCreateWindow failed!");
            }
            LaunchTimeline::Mark("window_created");
            LaunchTimeline::PollEvents();
            ++s_GLFWWindowCount;
        }

        // GLFW_SCALE_TO_MONITOR (set above on a high-DPI monitor) makes glfwCreateWindow
        // resize the window to props * content scale BEFORE any size callback exists, so
        // WindowData would otherwise keep the requested size until the first real resize:
        // a 1280x720 request on a 150% display is a 1920x1080 window that GetWidth() /
        // GetHeight() reported as 1280x720 (issue #607 — it hid the right-hand dock from
        // olo_input_inject's window-space bounds check). Read the size the window got.
        {
            int createdWidth = 0;
            int createdHeight = 0;
            GLFWAPI::glfwGetWindowSize(m_Window, &createdWidth, &createdHeight);
            if (createdWidth > 0 && createdHeight > 0)
            {
                m_Data.Width = static_cast<u32>(createdWidth);
                m_Data.Height = static_cast<u32>(createdHeight);
            }
        }

        m_Display.Windowed.Width = static_cast<int>(m_Data.Width);
        m_Display.Windowed.Height = static_cast<int>(m_Data.Height);
        if (props.Mode != WindowMode::Windowed)
        {
            // Exclusive fullscreen asks the monitor for the props' fullscreen mode (zero: the
            // desktop's); borderless covers the monitor.
            const DisplayModeRequest request{ props.Mode, props.FullscreenMode.Width, props.FullscreenMode.Height,
                                              props.FullscreenMode.RefreshRate };
            if (GLFWDisplay::Apply(m_Window, WindowMode::Windowed, m_Display, request))
                m_Mode = props.Mode;
            int width = 0;
            int height = 0;
            GLFWAPI::glfwGetWindowSize(m_Window, &width, &height);
            if (width > 0 && height > 0)
            {
                m_Data.Width = static_cast<u32>(width);
                m_Data.Height = static_cast<u32>(height);
            }
            if (props.Visible)
                GLFWAPI::glfwShowWindow(m_Window);
        }

        // Enable dark title bar on Windows 10 1809+ / Windows 11
        {
            HWND hwnd = GLFWAPI::glfwGetWin32Window(m_Window);
            BOOL constexpr darkMode = TRUE;
            // DWMWA_USE_IMMERSIVE_DARK_MODE = 20 (works on Win10 1809+,
            // enum value may not be in older SDKs)
            ::DwmSetWindowAttribute(hwnd, 20, &darkMode, sizeof(darkMode));

            // Set taskbar / window icon from embedded resource (ID 1)
            HICON hIcon = ::LoadIconW(::GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
            if (hIcon)
            {
                ::SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(hIcon));
                ::SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(hIcon));
            }
        }

        if (props.Visible && LaunchProgressChannel::Active)
        {
            const HWND hwnd = GLFWAPI::glfwGetWin32Window(m_Window);
            if (::SetWindowSubclass(hwnd, PaintStartup, 1, reinterpret_cast<DWORD_PTR>(&m_StartupPainted)))
            {
                m_StartupPainter = true;
                ::RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
            }
        }

        // Context creation/init can legitimately fail — the Vulkan bring-up REFUSES
        // to initialise (throws) when the device is below ADR 0010's capability
        // contract. The constructor must not leak the GLFW window or its refcount
        // on that path: ~WindowsWindow never runs when Init throws.
        m_Context = GraphicsContext::Create(m_Window);
        if (!m_Context)
        {
            GLFWAPI::glfwDestroyWindow(m_Window);
            m_Window = nullptr;
            --s_GLFWWindowCount;
            if (0 == s_GLFWWindowCount)
            {
                GLFWAPI::glfwTerminate();
            }
            throw std::runtime_error("Failed to create graphics context!");
        }
        // Rethrown AFTER the handler, not inside it: under clang-cl + ASan a throw
        // executed lexically inside a catch handler faults in __CxxFrameHandler3
        // (build-trees-and-windows-asan.md §4b, issue #1193). Capture, clean up, rethrow.
        std::exception_ptr createFailure;
        try
        {
            m_Context->Init();
        }
        catch (...)
        {
            createFailure = std::current_exception();
        }
        if (createFailure)
        {
            m_Context.reset();
            GLFWAPI::glfwDestroyWindow(m_Window);
            m_Window = nullptr;
            --s_GLFWWindowCount;
            if (0 == s_GLFWWindowCount)
            {
                GLFWAPI::glfwTerminate();
            }
            std::rethrow_exception(createFailure);
        }

        GLFWAPI::glfwSetWindowUserPointer(m_Window, &m_Data);
        SetVSync(false);

        // Set GLFW callbacks
        GLFWAPI::glfwSetWindowSizeCallback(m_Window, [](GLFWwindow* const window, const int width, const int height)
                                           {
			WindowData& data = *static_cast<WindowData*>(GLFWAPI::glfwGetWindowUserPointer(window));
			data.Width = width;
			data.Height = height;

			WindowResizeEvent event(width, height);
			data.EventCallback(event); });

        GLFWAPI::glfwSetWindowCloseCallback(m_Window, [](GLFWwindow* const window)
                                            {
			WindowData const& data = *static_cast<WindowData*>(GLFWAPI::glfwGetWindowUserPointer(window));
			WindowCloseEvent event;
			data.EventCallback(event); });

        GLFWAPI::glfwSetKeyCallback(m_Window, [](GLFWwindow* const window, const int key, const int, const int action, const int)
                                    {
			WindowData const& data = *static_cast<WindowData*>(GLFWAPI::glfwGetWindowUserPointer(window));

			switch (action)
			{
				case GLFW_PRESS:
				{
					Input::OnKeyAction(static_cast<OloEngine::KeyCode>(key), true);
					KeyPressedEvent event(static_cast<OloEngine::KeyCode>(key), false);
					data.EventCallback(event);
					break;
				}
				case GLFW_RELEASE:
				{
					Input::OnKeyAction(static_cast<OloEngine::KeyCode>(key), false);
					KeyReleasedEvent event(static_cast<OloEngine::KeyCode>(key));
					data.EventCallback(event);
					break;
				}
				case GLFW_REPEAT:
				{
					Input::OnKeyRepeat(static_cast<OloEngine::KeyCode>(key));
					KeyPressedEvent event(static_cast<OloEngine::KeyCode>(key), true);
					data.EventCallback(event);
					break;
				}
			} });

        GLFWAPI::glfwSetCharCallback(m_Window, [](GLFWwindow* const window, const unsigned int keycode)
                                     {
			WindowData const& data = *static_cast<WindowData*>(GLFWAPI::glfwGetWindowUserPointer(window));

			// Record the typed codepoint so polled consumers (e.g. UI text
			// fields, which run off Input rather than the event stream) see it.
			Input::OnCharTyped(static_cast<u32>(keycode));

			KeyTypedEvent event(static_cast<OloEngine::KeyCode>(keycode));
			data.EventCallback(event); });

        GLFWAPI::glfwSetMouseButtonCallback(m_Window, [](GLFWwindow* const window, const int button, const int action, const int)
                                            {
			WindowData const& data = *static_cast<WindowData*>(GLFWAPI::glfwGetWindowUserPointer(window));

			switch (action)
			{
				case GLFW_PRESS:
				{
					MouseButtonPressedEvent event(static_cast<OloEngine::MouseCode>(button));
					data.EventCallback(event);
					break;
				}
				case GLFW_RELEASE:
				{
					MouseButtonReleasedEvent event(static_cast<OloEngine::MouseCode>(button));
					data.EventCallback(event);
					break;
				}
			} });

        GLFWAPI::glfwSetScrollCallback(m_Window, [](GLFWwindow* const window, const f64 xOffset, const f64 yOffset)
                                       {
			WindowData const& data = *static_cast<WindowData*>(GLFWAPI::glfwGetWindowUserPointer(window));

			Input::OnMouseScrolled(static_cast<f32>(xOffset), static_cast<f32>(yOffset));
			MouseScrolledEvent event(static_cast<f32>(xOffset), static_cast<f32>(yOffset));
			data.EventCallback(event); });

        GLFWAPI::glfwSetCursorPosCallback(m_Window, [](GLFWwindow* const window, const f64 xPos, const f64 yPos)
                                          {
			WindowData const& data = *static_cast<WindowData*>(GLFWAPI::glfwGetWindowUserPointer(window));

			MouseMovedEvent event(static_cast<f32>(xPos), static_cast<f32>(yPos));
			data.EventCallback(event); });
    }

    void WindowsWindow::Shutdown()
    {
        OLO_PROFILE_FUNCTION();

        // Destroy the graphics context BEFORE the window: the Vulkan context owns a
        // VkSurfaceKHR created from this window, and GLFW requires the surface to be
        // destroyed first. (The GL context is a trivial destructor — it dies with
        // the window either way — so this is a no-op reorder on the GL path.)
        m_Context.reset();

        if (m_Window)
        {
            GLFWAPI::glfwDestroyWindow(m_Window);
            m_Window = nullptr;
            --s_GLFWWindowCount;
        }

        if (0 == s_GLFWWindowCount)
        {
            GLFWAPI::glfwTerminate();
        }
    }

    void WindowsWindow::OnUpdate()
    {
        OLO_PROFILE_FUNCTION();

        PollEvents();
        SwapBuffers();
    }

    void WindowsWindow::PollEvents()
    {
        OLO_PROFILE_FUNCTION();

        GLFWAPI::glfwPollEvents();
        LaunchTimeline::PollEvents();
    }

    void WindowsWindow::SwapBuffers()
    {
        OLO_PROFILE_FUNCTION();

        if (std::exchange(m_StartupPainter, false))
            ::RemoveWindowSubclass(GLFWAPI::glfwGetWin32Window(m_Window), PaintStartup, 1);
        m_Context->SwapBuffers();
    }

    void WindowsWindow::SetVSync(const bool enabled)
    {
        OLO_PROFILE_FUNCTION();

        // glfwSwapInterval needs a current GL context; under Vulkan (GLFW_NO_API)
        // it would only raise a GLFW error. Present pacing there is the swapchain's
        // present mode, which the context applies (#1533).
        if (Renderer::GetAPI() != RendererAPI::API::Vulkan)
        {
            if (enabled)
            {
                GLFWAPI::glfwSwapInterval(1);
            }
            else
            {
                GLFWAPI::glfwSwapInterval(0);
            }
        }
        else if (m_Context)
        {
            m_Context->SetVSync(enabled);
        }

        m_Data.VSync = enabled;
    }

    void WindowsWindow::SetTitle(const std::string& title)
    {
        m_Data.Title = title;
        GLFWAPI::glfwSetWindowTitle(m_Window, title.c_str());
    }

    u32 WindowsWindow::GetFramebufferWidth() const
    {
        int width;
        int height;
        glfwGetFramebufferSize(m_Window, &width, &height);
        return static_cast<u32>(width);
    }

    u32 WindowsWindow::GetFramebufferHeight() const
    {
        int width;
        int height;
        glfwGetFramebufferSize(m_Window, &width, &height);
        return static_cast<u32>(height);
    }

    bool WindowsWindow::SetDisplayMode(const DisplayModeRequest& request)
    {
        OLO_PROFILE_FUNCTION();

        if (!GLFWDisplay::Apply(m_Window, m_Mode, m_Display, request))
            return false;
        m_Mode = request.Mode;
        // The resize callback has updated Width/Height if the size changed; a mode change at the
        // same size (borderless to exclusive at the desktop mode) leaves them as they are.
        return true;
    }

    TArray<VideoMode> WindowsWindow::GetVideoModes() const
    {
        return GLFWDisplay::VideoModes(GLFWDisplay::MonitorOf(m_Window));
    }

    VideoMode WindowsWindow::GetDesktopMode() const
    {
        return GLFWDisplay::DesktopMode(m_Window, m_Display);
    }

    VideoMode WindowsWindow::GetCurrentVideoMode() const
    {
        return GLFWDisplay::CurrentMode(GLFWDisplay::MonitorOf(m_Window));
    }

} // namespace OloEngine
