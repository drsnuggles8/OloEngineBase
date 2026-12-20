#include "OloEnginePCH.h"
#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/LaunchTimeline.h"
#include "OloEngine/Events/ApplicationEvent.h"
#include "OloEngine/Events/MouseEvent.h"
#include "OloEngine/Events/KeyEvent.h"
#include "OloEngine/Renderer/Renderer.h"
#include "Platform/OpenGL/OpenGLContext.h"
#include "Platform/Linux/LinuxWindow.h"

#include <algorithm>
#include <stdexcept>

namespace OloEngine
{

    f32 Window::s_HighDPIScaleFactor = 1.0f;

    static u8 s_GLFWWindowCount = 0;

    static void GLFWErrorCallback(int error, const char* description)
    {
        OLO_CORE_ERROR("GLFW Error ({0}): {1}", error, description);
    }

    LinuxWindow::LinuxWindow(const WindowProps& props)
    {
        OLO_PROFILE_FUNCTION();

        Init(props);
    }

    LinuxWindow::~LinuxWindow()
    {
        OLO_PROFILE_FUNCTION();

        Shutdown();
    }

    void LinuxWindow::Init(const WindowProps& props)
    {
        OLO_PROFILE_FUNCTION();

        m_Data.Title = props.Title;
        m_Data.Width = props.Width;
        m_Data.Height = props.Height;

        OLO_CORE_INFO("Creating window {0}, ({1}, {2})", props.Title, props.Width, props.Height);

        if (0 == s_GLFWWindowCount)
        {
            OLO_PROFILE_SCOPE("glfwInit");

            GLFWAPI::glfwSetErrorCallback(GLFWErrorCallback);
            const int success = GLFWAPI::glfwInit();
            OLO_CORE_ASSERT(success, "Could not initialize GLFW!");
        }

        {
            OLO_PROFILE_SCOPE("glfwCreateWindow");

            s_HighDPIScaleFactor = 1.0f;
            GLFWAPI::glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_FALSE);

            if (GLFWmonitor* monitor = GLFWAPI::glfwGetPrimaryMonitor())
            {
                f32 xscale{};
                f32 yscale{};
                GLFWAPI::glfwGetMonitorContentScale(monitor, &xscale, &yscale);

                if ((xscale > 1.0f) || (yscale > 1.0f))
                {
                    s_HighDPIScaleFactor = std::max(xscale, yscale);
                    GLFWAPI::glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);
                }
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
                GLFWAPI::glfwWindowHint(GLFW_OPENGL_DEBUG_CONTEXT, GLFW_TRUE);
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

        m_Context = GraphicsContext::Create(m_Window);
        if (!m_Context)
        {
            GLFWAPI::glfwDestroyWindow(m_Window);
            m_Window = nullptr;
            --s_GLFWWindowCount;
            throw std::runtime_error("Failed to create graphics context!");
        }
        m_Context->Init();

        GLFWAPI::glfwSetWindowUserPointer(m_Window, &m_Data);
        SetVSync(false);

        // Set GLFW callbacks
        GLFWAPI::glfwSetWindowSizeCallback(m_Window, [](GLFWwindow* const window, const int width, const int height)
                                           {
            WindowData& data = *static_cast<WindowData*>(GLFWAPI::glfwGetWindowUserPointer(window));
            data.Width = static_cast<unsigned int>(std::max(0, width));
            data.Height = static_cast<unsigned int>(std::max(0, height));

            WindowResizeEvent event(static_cast<int>(data.Width), static_cast<int>(data.Height));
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

    void LinuxWindow::Shutdown()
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

    void LinuxWindow::OnUpdate()
    {
        OLO_PROFILE_FUNCTION();

        PollEvents();
        SwapBuffers();
    }

    void LinuxWindow::PollEvents()
    {
        OLO_PROFILE_FUNCTION();

        GLFWAPI::glfwPollEvents();
        LaunchTimeline::PollEvents();
    }

    void LinuxWindow::SwapBuffers()
    {
        OLO_PROFILE_FUNCTION();

        m_Context->SwapBuffers();
    }

    void LinuxWindow::SetVSync(const bool enabled)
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

    void LinuxWindow::SetTitle(const std::string& title)
    {
        m_Data.Title = title;
        GLFWAPI::glfwSetWindowTitle(m_Window, title.c_str());
    }

    u32 LinuxWindow::GetFramebufferWidth() const
    {
        int width{};
        int height{};
        GLFWAPI::glfwGetFramebufferSize(m_Window, &width, &height);
        return static_cast<u32>(width);
    }

    u32 LinuxWindow::GetFramebufferHeight() const
    {
        int width{};
        int height{};
        GLFWAPI::glfwGetFramebufferSize(m_Window, &width, &height);
        return static_cast<u32>(height);
    }

    bool LinuxWindow::SetDisplayMode(const DisplayModeRequest& request)
    {
        OLO_PROFILE_FUNCTION();

        if (!GLFWDisplay::Apply(m_Window, m_Mode, m_Display, request))
            return false;
        m_Mode = request.Mode;
        // X11 reports the new size with ConfigureNotify, which the next glfwPollEvents turns into
        // the resize callback: Width/Height keep the old size until then (Window.h).
        return true;
    }

    TArray<VideoMode> LinuxWindow::GetVideoModes() const
    {
        return GLFWDisplay::VideoModes(GLFWDisplay::MonitorOf(m_Window));
    }

    VideoMode LinuxWindow::GetDesktopMode() const
    {
        return GLFWDisplay::DesktopMode(m_Window, m_Display);
    }

    VideoMode LinuxWindow::GetCurrentVideoMode() const
    {
        return GLFWDisplay::CurrentMode(GLFWDisplay::MonitorOf(m_Window));
    }

} // namespace OloEngine
