// Copyright Epic Games, Inc. All Rights Reserved.
// Ported to OloEngine

#include "OloEnginePCH.h"
#include "OloEngine/HAL/PlatformProcess.h"
#include "OloEngine/Core/Log.h"

#ifdef OLO_PLATFORM_WINDOWS

#include "Platform/Windows/WindowsHWrapper.h"
#include <algorithm> // For std::min
#include <malloc.h>  // For _alloca
#include <vector>

namespace OloEngine
{
    int FPlatformProcess::TranslateThreadPriority(EThreadPriority Priority)
    {
        switch (Priority)
        {
            case EThreadPriority::TPri_AboveNormal:
                return THREAD_PRIORITY_ABOVE_NORMAL;
            case EThreadPriority::TPri_Normal:
                return THREAD_PRIORITY_NORMAL;
            case EThreadPriority::TPri_BelowNormal:
                return THREAD_PRIORITY_BELOW_NORMAL;
            case EThreadPriority::TPri_Highest:
                return THREAD_PRIORITY_HIGHEST;
            case EThreadPriority::TPri_TimeCritical:
                return THREAD_PRIORITY_HIGHEST;
            case EThreadPriority::TPri_Lowest:
                return THREAD_PRIORITY_LOWEST;
            // There is no such thing as slightly below normal on Windows.
            // This can't be below normal since we don't want latency sensitive tasks
            // to go to efficient cores on Alder Lake (hybrid architecture).
            case EThreadPriority::TPri_SlightlyBelowNormal:
                return THREAD_PRIORITY_NORMAL;
            default:
                return THREAD_PRIORITY_NORMAL;
        }
    }

    void* FPlatformProcess::GetCurrentThreadHandle()
    {
        return ::GetCurrentThread();
    }

    void FPlatformProcess::SetThreadAffinityMask(u64 AffinityMask)
    {
        if (AffinityMask != GetNoAffinityMask())
        {
            ::SetThreadAffinityMask(::GetCurrentThread(), static_cast<DWORD_PTR>(AffinityMask));
        }
    }

    void FPlatformProcess::SetThreadPriority(EThreadPriority Priority)
    {
        ::SetThreadPriority(::GetCurrentThread(), TranslateThreadPriority(Priority));
    }

    void FPlatformProcess::SetThreadPriority(std::thread& Thread, EThreadPriority Priority)
    {
        if (Thread.joinable())
        {
            HANDLE Handle = static_cast<HANDLE>(Thread.native_handle());
            ::SetThreadPriority(Handle, TranslateThreadPriority(Priority));
        }
    }

    void FPlatformProcess::SetThreadName(const char* Name)
    {
        // Windows 10 1607+ supports SetThreadDescription for thread naming
        // This shows up in debuggers and profilers
        if (Name)
        {
            // Convert UTF-8 to wide string
            int WideLen = ::MultiByteToWideChar(CP_UTF8, 0, Name, -1, nullptr, 0);
            if (WideLen <= 0)
            {
                return;
            }

            // Use stack allocation for reasonably-sized names; fall back to heap
            // for anything that could risk a stack overflow via _alloca.
            constexpr int MaxStackWideLen = 4096;
            wchar_t* WideName = nullptr;
            std::vector<wchar_t> HeapBuffer;
            if (WideLen <= MaxStackWideLen)
            {
                WideName = static_cast<wchar_t*>(_alloca(static_cast<sizet>(WideLen) * sizeof(wchar_t)));
            }
            else
            {
                HeapBuffer.resize(static_cast<sizet>(WideLen));
                WideName = HeapBuffer.data();
            }

            if (::MultiByteToWideChar(CP_UTF8, 0, Name, -1, WideName, WideLen) == 0)
            {
                return;
            }

            // SetThreadDescription is available on Windows 10 1607+
            // We use GetProcAddress to avoid requiring the newer SDK
            typedef HRESULT(WINAPI * SetThreadDescriptionFn)(HANDLE, PCWSTR);
            static SetThreadDescriptionFn SetThreadDescriptionPtr = nullptr;
            if (static bool bChecked = false; !bChecked)
            {
                if (HMODULE hKernel32 = ::GetModuleHandleW(L"kernel32.dll"); hKernel32)
                {
                    SetThreadDescriptionPtr = reinterpret_cast<SetThreadDescriptionFn>(
                        ::GetProcAddress(hKernel32, "SetThreadDescription"));
                }
                bChecked = true;
            }

            if (SetThreadDescriptionPtr)
            {
                SetThreadDescriptionPtr(::GetCurrentThread(), WideName);
            }
        }
    }

    void FPlatformProcess::YieldThread()
    {
        ::SwitchToThread();
    }

    void FPlatformProcess::SetThreadGroupAffinity(u64 AffinityMask, u16 ProcessorGroup)
    {
        if (AffinityMask == GetNoAffinityMask())
        {
            return;
        }

        // Use SetThreadGroupAffinity for multi-group systems (>64 cores)
        // This API is available on Windows 7+ and is required for systems with >64 logical processors
        GROUP_AFFINITY GroupAffinity = {};
        GroupAffinity.Mask = static_cast<KAFFINITY>(AffinityMask);
        GroupAffinity.Group = ProcessorGroup;

        ::SetThreadGroupAffinity(::GetCurrentThread(), &GroupAffinity, nullptr);
    }

    std::optional<std::string> FPlatformProcess::RunHiddenCaptureStdout(const std::string& commandLine, u32 timeoutMs)
    {
        SECURITY_ATTRIBUTES inherit{};
        inherit.nLength = sizeof(inherit);
        inherit.bInheritHandle = TRUE;

        HANDLE readEnd = nullptr;
        HANDLE writeEnd = nullptr;
        if (!::CreatePipe(&readEnd, &writeEnd, &inherit, 0))
        {
            OLO_CORE_WARN("[Process] Could not create a pipe for '{}' (error {})", commandLine, ::GetLastError());
            return std::nullopt;
        }
        ::SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);

        // The child inherits exactly one handle, its stdout. Without the list it would
        // inherit every inheritable handle in the process, including a pipe another
        // thread is setting up at the same moment, and that pipe would then never see
        // end of file until this child exits.
        SIZE_T attributeSize = 0;
        ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeSize);
        std::vector<u8> attributeStorage(attributeSize);
        auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeStorage.data());
        HANDLE inherited[] = { writeEnd };
        if (!::InitializeProcThreadAttributeList(attributes, 1, 0, &attributeSize) ||
            !::UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited),
                                         nullptr, nullptr))
        {
            OLO_CORE_WARN("[Process] Could not restrict handle inheritance for '{}' (error {})", commandLine,
                          ::GetLastError());
            ::CloseHandle(readEnd);
            ::CloseHandle(writeEnd);
            return std::nullopt;
        }

        STARTUPINFOEXA startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput = nullptr;
        startup.StartupInfo.hStdOutput = writeEnd;
        startup.StartupInfo.hStdError = nullptr; // discarded, as the callers' old "2>nul" did
        startup.lpAttributeList = attributes;

        // One program and its arguments, started directly: no shell in between, so
        // nothing resolves an unqualified cmd.exe and a timeout reaches the program
        // itself. A program that exists only as a .cmd/.bat shim does not start; that
        // is logged below.
        std::string mutableCommand = commandLine;
        PROCESS_INFORMATION process{};
        const BOOL started = ::CreateProcessA(nullptr, mutableCommand.data(), nullptr, nullptr, TRUE,
                                              CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
                                              nullptr, nullptr, &startup.StartupInfo, &process);
        const DWORD startError = ::GetLastError();
        ::DeleteProcThreadAttributeList(attributes);
        // Our copy of the write end must close, or the read loop never sees end of file.
        ::CloseHandle(writeEnd);
        if (!started)
        {
            OLO_CORE_WARN("[Process] Could not start '{}' (error {}); it must be an executable on PATH, not a "
                          ".cmd/.bat shim",
                          commandLine, startError);
            ::CloseHandle(readEnd);
            return std::nullopt;
        }

        // A job lets a timeout end everything the program started, not just the
        // program. Only a timeout uses it: a command that succeeds may leave detached
        // children (git's background maintenance) running.
        HANDLE job = ::CreateJobObjectA(nullptr, nullptr);
        if (job == nullptr || !::AssignProcessToJobObject(job, process.hProcess))
        {
            OLO_CORE_WARN("[Process] '{}' runs outside a job (error {}): a timeout ends only the program, not "
                          "what it started",
                          commandLine, ::GetLastError());
            if (job != nullptr)
            {
                ::CloseHandle(job);
                job = nullptr;
            }
        }
        ::ResumeThread(process.hThread);

        std::string output;
        const ULONGLONG deadline = ::GetTickCount64() + timeoutMs;
        bool timedOut = false;
        for (;;)
        {
            // Checked on every pass, so a child that never stops writing is still cut off.
            if (::GetTickCount64() >= deadline)
            {
                timedOut = true;
                break;
            }
            DWORD available = 0;
            if (!::PeekNamedPipe(readEnd, nullptr, 0, nullptr, &available, nullptr))
            {
                break; // the child closed its end: everything has been read
            }
            if (available > 0)
            {
                char buffer[256];
                DWORD read = 0;
                if (!::ReadFile(readEnd, buffer, (std::min<DWORD>)(available, static_cast<DWORD>(sizeof(buffer))), &read,
                                nullptr) ||
                    read == 0)
                {
                    break;
                }
                output.append(buffer, read);
                continue;
            }
            // Nothing to read: done once the program has exited and the pipe is still
            // empty, even if something it started keeps a copy of stdout open.
            if (::WaitForSingleObject(process.hProcess, 10) == WAIT_OBJECT_0)
            {
                DWORD left = 0;
                if (!::PeekNamedPipe(readEnd, nullptr, 0, nullptr, &left, nullptr) || left == 0)
                {
                    break;
                }
            }
        }

        // The pipe can close before the process ends; whatever is still running when
        // the deadline passes is killed, never left behind.
        if (!timedOut)
        {
            const ULONGLONG now = ::GetTickCount64();
            const DWORD remaining = now >= deadline ? 0 : static_cast<DWORD>(deadline - now);
            timedOut = ::WaitForSingleObject(process.hProcess, remaining) != WAIT_OBJECT_0;
        }
        if (timedOut)
        {
            if (job != nullptr)
            {
                ::TerminateJobObject(job, 1);
            }
            ::TerminateProcess(process.hProcess, 1);
            ::WaitForSingleObject(process.hProcess, 5000);
        }
        if (job != nullptr)
        {
            ::CloseHandle(job);
        }
        DWORD exitCode = 1;
        ::GetExitCodeProcess(process.hProcess, &exitCode);
        ::CloseHandle(process.hThread);
        ::CloseHandle(process.hProcess);
        ::CloseHandle(readEnd);

        if (timedOut)
        {
            OLO_CORE_WARN("[Process] '{}' did not finish within {} ms; killed", commandLine, timeoutMs);
            return std::nullopt;
        }
        if (exitCode != 0)
        {
            return std::nullopt;
        }
        return output;
    }

} // namespace OloEngine

#endif // OLO_PLATFORM_WINDOWS
