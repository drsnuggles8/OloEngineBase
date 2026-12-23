// No test program opens a window when it crashes: not for abort(), a failed CRT
// assert, a CRT runtime error or an unhandled exception. The owner works on the
// machine the tests run on, and an unattended run parks on a box forever.
//
// gtest does part of this inside UnitTest::Run(), which leaves out: everything
// before RUN_ALL_TESTS and after it (static initialisers, start-up, teardown),
// every run with --gtest_catch_exceptions=0, and _CRT_ERROR reports, which still
// open the box. Its settings also cost two things this file gives back:
//   - a failed _ASSERTE prints and carries on, and the run exits 0;
//   - Windows writes no crash dump for a process without a fault box.
//
// Compiled into every test executable (OloEngine-Tests, each game module's
// tests, the fuzzers), so it includes neither gtest nor an engine header.
// Nothing calls it: it installs itself before any ordinary static initialiser.
//
// The dump is <exe>.<pid>.dmp in --olo-crash-dump-dir=<dir>, else in
// %LOCALAPPDATA%\CrashDumps, where Windows puts its own.

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <DbgHelp.h>
#include <shellapi.h>

#include <atomic>
#include <crtdbg.h>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <iterator>
#include <string_view>

#pragma comment(lib, "Dbghelp.lib")
#pragma comment(lib, "Shell32.lib")

namespace
{
    // Constant-initialised: used from the first static initialiser on.
    constexpr DWORD kPathChars = 1024;
    wchar_t s_DumpDir[kPathChars] = {};
    LPTOP_LEVEL_EXCEPTION_FILTER s_PreviousFilter = nullptr;
    std::atomic<DWORD> s_DumpThread{ 0 }; // the thread that writes the process's one dump
    std::atomic<bool> s_DumpDone{ false };

    // Straight to the handle: the crashing thread may hold the CRT's stream lock.
    void WriteStderr(std::string_view text) noexcept
    {
        const HANDLE handle = ::GetStdHandle(STD_ERROR_HANDLE);
        DWORD written = 0;
        if (handle != nullptr && handle != INVALID_HANDLE_VALUE)
            (void)::WriteFile(handle, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    }

    void ResolveDumpDir()
    {
        wchar_t requested[kPathChars] = {};
        int argc = 0;
        if (wchar_t** const argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc))
        {
            constexpr std::wstring_view kFlag = L"--olo-crash-dump-dir=";
            for (int i = 1; i < argc; ++i)
            {
                const std::wstring_view arg = argv[i];
                if (arg.starts_with(kFlag) && arg.size() - kFlag.size() < kPathChars)
                    ::wcscpy_s(requested, argv[i] + kFlag.size());
            }
            ::LocalFree(static_cast<HLOCAL>(argv));
        }
        if (requested[0] == L'\0')
        {
            const DWORD length = ::ExpandEnvironmentStringsW(L"%LOCALAPPDATA%\\CrashDumps", requested, kPathChars);
            if (length == 0 || length > kPathChars)
                requested[0] = L'\0';
        }
        // Absolute now: a test main may change the working directory.
        const DWORD length = ::GetFullPathNameW(requested, kPathChars, s_DumpDir, nullptr);
        if (length == 0 || length >= kPathChars)
            s_DumpDir[0] = L'\0';
    }

    void WriteDump(EXCEPTION_POINTERS* exception) noexcept
    {
        // A death test's child is meant to die; gtest reports it.
        if (std::wcsstr(::GetCommandLineW(), L"--gtest_internal_run_death_test") != nullptr)
            return;

        const DWORD self = ::GetCurrentThreadId();
        DWORD owner = 0;
        if (!s_DumpThread.compare_exchange_strong(owner, self))
        {
            // One dump per process. Another thread's: let it finish before this one
            // ends the process. This thread's own: the dump is written, or crashed.
            for (int i = 0; owner != self && !s_DumpDone.load() && i < 600; ++i)
                ::Sleep(100);
            return;
        }

        wchar_t module[kPathChars] = {};
        (void)::GetModuleFileNameW(nullptr, module, kPathChars - 1);
        const wchar_t* const slash = std::wcsrchr(module, L'\\');
        wchar_t path[kPathChars + 300] = {};
        (void)::_snwprintf_s(path, _TRUNCATE, L"%ls\\%ls.%lu.dmp", s_DumpDir, slash != nullptr ? slash + 1 : module,
                             ::GetCurrentProcessId());

        (void)::CreateDirectoryW(s_DumpDir, nullptr);
        const HANDLE file = ::CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        BOOL ok = FALSE;
        DWORD error = ::GetLastError();
        if (file != INVALID_HANDLE_VALUE)
        {
            MINIDUMP_EXCEPTION_INFORMATION info{ self, exception, FALSE };
            const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithThreadInfo |
                                                         MiniDumpWithIndirectlyReferencedMemory);
            ok = ::MiniDumpWriteDump(::GetCurrentProcess(), ::GetCurrentProcessId(), file, type, &info, nullptr, nullptr);
            error = ::GetLastError();
            ::CloseHandle(file);
        }

        char message[2 * kPathChars] = {};
        if (ok != FALSE)
            (void)::_snprintf_s(message, _TRUNCATE, "[ CRASH DUMP ] exception 0x%08lX on thread %lu: %ls\n",
                                exception->ExceptionRecord->ExceptionCode, self, path);
        else
            (void)::_snprintf_s(message, _TRUNCATE,
                                "[ CRASH DUMP ] exception 0x%08lX on thread %lu: NOT WRITTEN to %ls (error %lu)\n",
                                exception->ExceptionRecord->ExceptionCode, self, path, error);
        WriteStderr(message);
        s_DumpDone.store(true);
    }

    LONG WINAPI OnUnhandledException(EXCEPTION_POINTERS* exception)
    {
        constexpr DWORD kCppException = 0xE06D7363;
        WriteDump(exception);
        // The CRT's own filter turns a C++ exception into std::terminate.
        if (exception->ExceptionRecord->ExceptionCode == kCppException && s_PreviousFilter != nullptr)
            return s_PreviousFilter(exception);
        return EXCEPTION_EXECUTE_HANDLER; // ends the process with the exception's code
    }

    // Returning lets abort() finish: _exit(3).
    void __cdecl OnAbort(int)
    {
        // The CRT resets the handler before it calls it. Keep a second thread's
        // abort from ending the process while the dump is being written.
        (void)std::signal(SIGABRT, OnAbort);
        CONTEXT context{};
        ::RtlCaptureContext(&context);
        EXCEPTION_RECORD record{};
        record.ExceptionCode = static_cast<DWORD>(0x40000015); // STATUS_FATAL_APP_EXIT
        record.ExceptionAddress = reinterpret_cast<void*>(context.Rip);
        EXCEPTION_POINTERS exception{ &record, &context };
        WriteDump(&exception);
    }

    void OnInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, std::uintptr_t)
    {
        WriteStderr("C runtime: invalid parameter passed to a C runtime function\n");
        std::abort();
    }

#ifdef _DEBUG
    // Runs before the CRT reports anything. An assert or error ends the run as a
    // failure; with only a report mode set, the program would carry on and exit 0.
    int __cdecl OnCrtReport(int type, char* message, int* result)
    {
        if (type != _CRT_ASSERT && type != _CRT_ERROR)
            return FALSE;
        if (::IsDebuggerPresent())
        {
            *result = 1; // break at the failing line
            return TRUE;
        }
        WriteStderr(type == _CRT_ASSERT ? "C runtime assert: " : "C runtime error: ");
        WriteStderr(message != nullptr ? message : "(no message)");
        WriteStderr("\n");
        std::abort();
    }

    int __cdecl OnCrtReportWide(int type, wchar_t* message, int* result)
    {
        char narrow[1024] = {};
        if (message != nullptr)
            (void)::_snprintf_s(narrow, _TRUNCATE, "%ls", message);
        return OnCrtReport(type, narrow, result);
    }
#endif

    bool Install()
    {
        ResolveDumpDir();
        (void)::SetErrorMode(::GetErrorMode() | SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
        s_PreviousFilter = ::SetUnhandledExceptionFilter(OnUnhandledException);
        (void)_set_error_mode(_OUT_TO_STDERR);
        (void)_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
        (void)std::signal(SIGABRT, OnAbort);
        (void)_set_invalid_parameter_handler(OnInvalidParameter);
#ifdef _DEBUG
        for (const int type : { _CRT_ASSERT, _CRT_ERROR })
        {
            (void)_CrtSetReportMode(type, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
            (void)_CrtSetReportFile(type, _CRTDBG_FILE_STDERR);
        }
        (void)_CrtSetReportHook2(_CRT_RPTHOOK_INSTALL, OnCrtReport);
        (void)_CrtSetReportHookW2(_CRT_RPTHOOK_INSTALL, OnCrtReportWide);
#endif
        return true;
    }
} // namespace

// The compiler's segment runs before the library's and every ordinary one.
#ifdef _MSC_VER
#pragma warning(disable : 4074) // initializers put in compiler reserved initialization area
#endif
#pragma init_seg(compiler)
[[maybe_unused]] const bool s_Installed = Install();

#endif // _WIN32
