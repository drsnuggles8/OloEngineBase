#include "OloEnginePCH.h"
#include "OloEngine/Core/ProcessConsole.h"

#include "OloEngine/Core/Log.h"

#include <cstdio>
#include <string_view>

#ifdef OLO_PLATFORM_WINDOWS
#include <Windows.h>
#include <io.h>
#endif

namespace OloEngine::ProcessConsole
{
#ifdef OLO_PLATFORM_WINDOWS
    namespace
    {
        [[nodiscard]] bool HasUsableHandle(DWORD stdHandle)
        {
            const HANDLE handle = ::GetStdHandle(stdHandle);
            return handle != nullptr && handle != INVALID_HANDLE_VALUE;
        }

        // Point one CRT stream and its Win32 std handle at the console, unless the
        // parent already gave the process a real handle for it (a redirect to a
        // file or a pipe), which wins.
        void ReopenOnConsole(FILE* stream, DWORD stdHandle, const char* device, const char* mode, bool hadHandle)
        {
            if (hadHandle)
            {
                return;
            }
            FILE* reopened = nullptr;
            if (::freopen_s(&reopened, device, mode, stream) != 0 || reopened == nullptr)
            {
                return;
            }
            ::SetStdHandle(stdHandle, reinterpret_cast<HANDLE>(::_get_osfhandle(::_fileno(reopened))));
        }
    } // namespace
#endif

    EState AttachIfRequested(int argc, char** argv)
    {
#ifdef OLO_PLATFORM_WINDOWS
        bool requested = false;
        for (int i = 1; i < argc; ++i)
        {
            if (std::string_view(argv[i]) == "--console")
            {
                requested = true;
                break;
            }
        }

        if (::GetConsoleWindow() != nullptr)
        {
            return EState::Inherited;
        }
        if (!requested)
        {
            return EState::NoConsole;
        }

        // Taken before the console exists: a handle the parent passed in (a
        // redirect) is the user's choice and stays.
        const bool hadOut = HasUsableHandle(STD_OUTPUT_HANDLE);
        const bool hadErr = HasUsableHandle(STD_ERROR_HANDLE);
        const bool hadIn = HasUsableHandle(STD_INPUT_HANDLE);

        EState state = EState::AttachFailed;
        if (::AttachConsole(ATTACH_PARENT_PROCESS))
        {
            state = EState::AttachedToParent;
        }
        else if (::AllocConsole())
        {
            state = EState::Allocated;
        }
        else
        {
            return EState::AttachFailed;
        }

        ReopenOnConsole(stdout, STD_OUTPUT_HANDLE, "CONOUT$", "w", hadOut);
        ReopenOnConsole(stderr, STD_ERROR_HANDLE, "CONOUT$", "w", hadErr);
        ReopenOnConsole(stdin, STD_INPUT_HANDLE, "CONIN$", "r", hadIn);
        return state;
#else
        (void)argc;
        (void)argv;
        return EState::NotApplicable;
#endif
    }

    void LogState(EState state)
    {
        switch (state)
        {
            case EState::NoConsole:
                OLO_CORE_INFO("[Console] No console window: the log goes to {} (and the editor's Console panel). "
                              "Pass --console to attach one.",
                              Log::Get().GetLogFileName());
                break;
            case EState::Inherited:
                OLO_CORE_INFO("[Console] Running with the console it was started with");
                break;
            case EState::AttachedToParent:
                OLO_CORE_INFO("[Console] --console: attached to the launching terminal's console");
                break;
            case EState::Allocated:
                OLO_CORE_INFO("[Console] --console: no parent console, opened a new console window");
                break;
            case EState::AttachFailed:
                OLO_CORE_WARN("[Console] --console: could not attach to or open a console; the log still goes to {}",
                              Log::Get().GetLogFileName());
                break;
            case EState::NotApplicable:
                break;
        }
    }
} // namespace OloEngine::ProcessConsole
