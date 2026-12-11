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
        // A redirect the parent set up: a file, a pipe, or (when charMayBeRedirect) a
        // character device that is not a console, i.e. NUL. A console handle the
        // shell passed down is not one; it is reopened like a missing handle. Called
        // after the attach, on the handle saved before it: only then does
        // GetConsoleMode tell this console from NUL. After AllocConsole the caller
        // passes false, because NUL and another console's handle then look alike.
        [[nodiscard]] bool IsRedirected(HANDLE handle, bool charMayBeRedirect)
        {
            if (handle == nullptr || handle == INVALID_HANDLE_VALUE)
            {
                return false;
            }
            const DWORD type = ::GetFileType(handle);
            if (type == FILE_TYPE_DISK || type == FILE_TYPE_PIPE)
            {
                return true;
            }
            DWORD mode = 0;
            return charMayBeRedirect && type == FILE_TYPE_CHAR && !::GetConsoleMode(handle, &mode);
        }

        // Point one CRT stream and its Win32 std handle at the console, unless the
        // parent redirected it, which wins: then the redirect handle saved before the
        // attach is put back, because AttachConsole replaces std handles a parent
        // passed without STARTF_USESTDHANDLES, which is how cmd.exe passes `> file`.
        void ReopenOnConsole(FILE* stream, DWORD stdHandle, const char* device, const char* mode, bool hadHandle,
                             HANDLE original)
        {
            if (hadHandle)
            {
                ::SetStdHandle(stdHandle, original);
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
        const HANDLE originalOut = ::GetStdHandle(STD_OUTPUT_HANDLE);
        const HANDLE originalErr = ::GetStdHandle(STD_ERROR_HANDLE);
        const HANDLE originalIn = ::GetStdHandle(STD_INPUT_HANDLE);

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

        // After AllocConsole a character handle that is not this console is either NUL
        // or another console's handle, and the two cannot be told apart: reopen it on
        // the new console. After AttachConsole it can only be NUL, which is kept.
        const bool charMayBeRedirect = state == EState::AttachedToParent;
        const bool hadOut = IsRedirected(originalOut, charMayBeRedirect);
        const bool hadErr = IsRedirected(originalErr, charMayBeRedirect);
        const bool hadIn = IsRedirected(originalIn, charMayBeRedirect);
        ReopenOnConsole(stdout, STD_OUTPUT_HANDLE, "CONOUT$", "w", hadOut, originalOut);
        ReopenOnConsole(stderr, STD_ERROR_HANDLE, "CONOUT$", "w", hadErr, originalErr);
        ReopenOnConsole(stdin, STD_INPUT_HANDLE, "CONIN$", "r", hadIn, originalIn);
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
                OLO_CORE_INFO("[Console] No console window: the log goes to {}. Pass --console to attach one.",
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
