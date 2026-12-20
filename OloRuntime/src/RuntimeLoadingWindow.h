#pragma once

#include "OloEngine/Core/LaunchProgress.h"
#include "OloEngine/Core/LaunchTimeline.h"
#include "OloEngine/Core/Log.h"

#include <string>

#ifdef OLO_PLATFORM_WINDOWS
#include <GLFW/glfw3.h>
#include <Windows.h>
#include <atomic>
#include <cstdio>
#include <future>
#include <thread>
#endif

namespace OloEngine
{
    // A graphics driver can hold the calling thread inside one link or draw
    // for several seconds. During that interval the visible HWND has its own
    // pump. Only the game thread touches GLFW, ImGui, the scene or the RHI.
    class RuntimeLoadingWindow
    {
      public:
        RuntimeLoadingWindow() = default;
        RuntimeLoadingWindow(const RuntimeLoadingWindow&) = delete;
        RuntimeLoadingWindow& operator=(const RuntimeLoadingWindow&) = delete;

        ~RuntimeLoadingWindow()
        {
            Stop();
        }

        bool Start([[maybe_unused]] const std::string& title, LaunchProgress initial,
                   [[maybe_unused]] void* game = nullptr)
        {
            LaunchProgressChannel::Active = &m_Channel;
            LaunchProgressChannel::Report(initial);
#ifdef OLO_PLATFORM_WINDOWS
            auto* window = static_cast<GLFWwindow*>(game);
            if (window && (glfwGetWindowMonitor(window) || !glfwGetWindowAttrib(window, GLFW_VISIBLE)))
                return false;

            // The first HWND fixes the process default. Match GLFW's
            // per-monitor mode before the panel can create that HWND.
            // If awareness is already set, respect it. On an incompatible
            // host let GLFW initialize normally without an earlier window.
            if (!window && !SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) &&
                GetAwarenessFromDpiAwarenessContext(GetThreadDpiAwarenessContext()) != DPI_AWARENESS_PER_MONITOR_AWARE)
                return false;

            m_Cancelled = false;
            std::promise<HWND> ready;
            auto painted = ready.get_future();
            m_Pump = std::jthread([this, title, signal = std::move(ready)](std::stop_token stop) mutable
                                  { Pump(stop, title, signal); });
            m_Handle = painted.get();
            if (m_Handle)
            {
                if (window)
                    glfwHideWindow(window);
                LaunchTimeline::Mark(window ? "transition_painted" : "splash_painted");
                return true;
            }
#endif
            return false;
        }

        [[nodiscard]] LaunchProgress Read() const
        {
            return Cancelled() ? LaunchProgress{ "Closing...", 0, 0 } : m_Channel.Read();
        }

        [[nodiscard]] bool Cancelled() const
        {
#ifdef OLO_PLATFORM_WINDOWS
            return m_Cancelled.load();
#else
            return false;
#endif
        }

        void Finish([[maybe_unused]] void* game)
        {
#ifdef OLO_PLATFORM_WINDOWS
            if (m_Handle && !Cancelled())
                glfwShowWindow(static_cast<GLFWwindow*>(game));
#endif
            Stop();
#ifdef OLO_PLATFORM_WINDOWS
            if (m_Paints > 0)
                OLO_CORE_INFO("[LaunchWindow] paints={} longest_tick_ms={}", m_Paints, m_MaxGapMs);
#endif
        }

      private:
        void Stop()
        {
            if (LaunchProgressChannel::Active == &m_Channel)
                LaunchProgressChannel::Active = nullptr;
#ifdef OLO_PLATFORM_WINDOWS
            if (m_Pump.joinable())
            {
                m_Pump.request_stop();
                // End a modal caption drag before joining.
                if (m_Handle)
                    PostMessageW(m_Handle, WM_CANCELMODE, 0, 0);
                m_Pump.join();
                m_Handle = nullptr;
            }
#endif
        }

        LaunchProgressChannel m_Channel;
#ifdef OLO_PLATFORM_WINDOWS
        std::atomic<bool> m_Cancelled{ false };
        HWND m_Handle = nullptr;
        std::jthread m_Pump;
        // Written only by the UI thread, read after joining it. GLFW poll
        // gaps still measure the game thread, not this window's pump.
        ULONGLONG m_LastTick = 0;
        ULONGLONG m_MaxGapMs = 0;
        u32 m_Paints = 0;
        LaunchProgress m_LastPaint;

        void Tick(HWND hwnd)
        {
            const auto now = GetTickCount64();
            m_MaxGapMs = std::max(m_MaxGapMs, now - m_LastTick);
            m_LastTick = now;
            const auto progress = Read();
            if (m_LastPaint.Label != progress.Label || m_LastPaint.Completed != progress.Completed || m_LastPaint.Total != progress.Total)
            {
                InvalidateRect(hwnd, nullptr, FALSE);
                UpdateWindow(hwnd);
            }
        }

        static void Paint(HWND hwnd, const LaunchProgress progress)
        {
            PAINTSTRUCT paint{};
            HDC dc = BeginPaint(hwnd, &paint);
            RECT client{};
            GetClientRect(hwnd, &client);
            const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
            SetDCBrushColor(dc, RGB(18, 35, 48));
            FillRect(dc, &client, brush);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(235, 244, 249));
            const auto old = SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
            char line[160]{};
            if (progress.Total)
                std::snprintf(line, sizeof(line), "%s    %llu / %llu", progress.Label,
                              static_cast<unsigned long long>(progress.Completed), static_cast<unsigned long long>(progress.Total));
            else
                std::snprintf(line, sizeof(line), "%s", progress.Label);
            RECT text{ 32, 24, client.right - 32, client.bottom / 2 };
            DrawTextA(dc, line, -1, &text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            SelectObject(dc, old);
            RECT bar{ 32, client.bottom / 2 + 8, client.right - 32, client.bottom / 2 + 14 };
            SetDCBrushColor(dc, RGB(54, 80, 95));
            FillRect(dc, &bar, brush);
            bar.right = bar.left + static_cast<LONG>(static_cast<float>(bar.right - bar.left) * progress.Fraction());
            SetDCBrushColor(dc, RGB(127, 215, 210));
            FillRect(dc, &bar, brush);
            EndPaint(hwnd, &paint);
        }

        static LRESULT CALLBACK Procedure(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
        {
            if (message == WM_NCCREATE)
            {
                const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
            }
            auto* self = reinterpret_cast<RuntimeLoadingWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            if (self && message == WM_CLOSE)
            {
                self->m_Cancelled = true;
                // A driver call cannot be interrupted. Keep the panel
                // responsive and acknowledge close until the next safe exit.
                self->Tick(hwnd);
                return 0;
            }
            if (self && message == WM_PAINT)
            {
                self->m_LastPaint = self->Read();
                Paint(hwnd, self->m_LastPaint);
                ++self->m_Paints;
                return 0;
            }
            if (self && message == WM_TIMER)
            {
                // A caption drag runs a modal Win32 loop. Keep painting
                // reported work even while the user holds the mouse down.
                self->Tick(hwnd);
                return 0;
            }
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }

        void Pump(std::stop_token stop, const std::string& title, std::promise<HWND>& ready)
        {
            WNDCLASSW cls{};
            cls.lpfnWndProc = Procedure;
            cls.hInstance = GetModuleHandleW(nullptr);
            cls.lpszClassName = L"OloRuntimeLoading";
            cls.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
            if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            {
                ready.set_value(nullptr);
                return;
            }
            wchar_t caption[256]{};
            MultiByteToWideChar(CP_UTF8, 0, title.c_str(), -1, caption, 256);
            RECT area{};
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
            constexpr int width = 460;
            constexpr int height = 172;
            HWND hwnd = CreateWindowExW(0, cls.lpszClassName, caption, WS_CAPTION | WS_SYSMENU,
                                        (area.left + area.right - width) / 2, (area.top + area.bottom - height) / 2,
                                        width, height, nullptr, nullptr, cls.hInstance, this);
            if (hwnd)
            {
                m_LastTick = GetTickCount64();
                SetTimer(hwnd, 1, 32, nullptr);
                ShowWindow(hwnd, SW_SHOW);
                UpdateWindow(hwnd);
            }
            ready.set_value(hwnd);
            if (!hwnd)
                return;
            while (!stop.stop_requested())
            {
                MSG message{};
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
                {
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
                Tick(hwnd);
                MsgWaitForMultipleObjectsEx(0, nullptr, 16, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            }
            Tick(hwnd);
            DestroyWindow(hwnd);
        }
#endif
    };
} // namespace OloEngine
