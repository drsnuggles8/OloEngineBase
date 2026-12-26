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
// tests, the fuzzers), so it does not include gtest. libFuzzer and
// AddressSanitizer report what they catch themselves, without a dump.
// Nothing calls it: it installs itself before any ordinary static initialiser.
//
// A second process writes the dump. MiniDumpWriteDump called in the crashing process
// suspends every other thread and then waits for a lock one of them may hold: 1 of
// 30 children that crashed during start-up hung that way.
//
// The dump is <exe>.<pid>.dmp in --olo-crash-dump-dir=<dir>, else in
// %LOCALAPPDATA%\CrashDumps, where Windows puts its own.

#ifdef _WIN32

#include "CrashDialogGuard.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Debug/CrashReporterPlatform.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <DbgHelp.h>
#include <shellapi.h>
#include <ShlObj.h>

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
    std::atomic<bool> s_DumpWritten{ false };

    // Straight to the handle: the crashing thread may hold the CRT's stream lock.
    // It takes little stack: an overflow may have left little.
    void WriteStderr(std::string_view text) noexcept
    {
        const HANDLE handle = ::GetStdHandle(STD_ERROR_HANDLE);
        DWORD written = 0;
        if (handle != nullptr && handle != INVALID_HANDLE_VALUE)
            (void)::WriteFile(handle, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    }

    // The command line of the process that writes the dump: this program again, with
    // the crashed process, its thread and the address of its EXCEPTION_POINTERS.
    constexpr std::wstring_view kDumperFlag = L"--olo-write-crash-dump-of=";

    // What one dump needs. Static: a stack overflow leaves no room for it.
    struct DumpJob
    {
        EXCEPTION_POINTERS* Exception;
        DWORD ThreadId;
        STARTUPINFOW Startup;
        PROCESS_INFORMATION Dumper;
        wchar_t Module[kPathChars];
        wchar_t Path[kPathChars + 300];
        wchar_t Command[4 * kPathChars];
        char Message[2 * kPathChars];
    };
    DumpJob s_Job = {};

    // In the second process: write the dump and end, before anything else of the
    // program runs. Returns when this is not that process.
    void DumpOtherProcessIfAsked(int argc, wchar_t** argv)
    {
        if (argc != 3 || !std::wstring_view(argv[1]).starts_with(kDumperFlag))
            return;
        DWORD processId = 0;
        DWORD threadId = 0;
        void* exception = nullptr;
        DWORD error = ERROR_INVALID_PARAMETER;
        if (::swscanf_s(argv[1] + kDumperFlag.size(), L"%lu,%lu,%p", &processId, &threadId, &exception) == 3)
        {
            HANDLE file = INVALID_HANDLE_VALUE;
            const HANDLE process = ::OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, processId);
            if (process == nullptr)
            {
                error = ::GetLastError();
            }
            else
            {
                file = ::CreateFileW(argv[2], GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (file == INVALID_HANDLE_VALUE)
                    error = ::GetLastError();
            }
            if (file != INVALID_HANDLE_VALUE)
            {
                MINIDUMP_EXCEPTION_INFORMATION info{ threadId, static_cast<EXCEPTION_POINTERS*>(exception), TRUE };
                const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithThreadInfo |
                                                             MiniDumpWithIndirectlyReferencedMemory);
                error = ::MiniDumpWriteDump(process, processId, file, type, &info, nullptr, nullptr) != FALSE
                            ? ERROR_SUCCESS
                            : ::GetLastError();
            }
        }
        // Not ExitProcess: no static of this program has been constructed yet.
        (void)::TerminateProcess(::GetCurrentProcess(), error);
    }

    void ReadCommandLine()
    {
        wchar_t requested[kPathChars] = {};
        int argc = 0;
        if (wchar_t** const argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc))
        {
            DumpOtherProcessIfAsked(argc, argv);
            constexpr std::wstring_view kFlag = L"--olo-crash-dump-dir=";
            for (int i = 1; i < argc; ++i)
            {
                const std::wstring_view arg = argv[i];
                if (!arg.starts_with(kFlag))
                    continue;
                if (arg.size() - kFlag.size() < kPathChars)
                    ::wcscpy_s(requested, argv[i] + kFlag.size());
                else
                    WriteStderr("[ CRASH DUMP ] --olo-crash-dump-dir is too long; a dump goes to %LOCALAPPDATA%\\CrashDumps\n");
            }
            ::LocalFree(static_cast<HLOCAL>(argv));
        }
        const bool explicitDir = requested[0] != L'\0';
        if (!explicitDir)
        {
            const DWORD length = ::GetEnvironmentVariableW(L"LOCALAPPDATA", requested, kPathChars);
            if (length == 0 || length >= kPathChars || ::wcscat_s(requested, L"\\CrashDumps") != 0)
                return; // no directory: WriteDump says so
        }
        // Absolute now: a test main may change the working directory.
        const DWORD length = ::GetFullPathNameW(requested, kPathChars, s_DumpDir, nullptr);
        if (length == 0 || length >= kPathChars)
            s_DumpDir[0] = L'\0';
        // With its parents, and now: a crash is no place to walk a path.
        else if (explicitDir)
            (void)::SHCreateDirectoryExW(nullptr, s_DumpDir, nullptr);
    }

    DWORD WINAPI RunDumpJob(void*)
    {
        DWORD error = ERROR_PATH_NOT_FOUND;
        if (s_DumpDir[0] != L'\0')
        {
            (void)::GetModuleFileNameW(nullptr, s_Job.Module, kPathChars - 1);
            const wchar_t* const slash = std::wcsrchr(s_Job.Module, L'\\');
            (void)::_snwprintf_s(s_Job.Path, _TRUNCATE, L"%ls\\%ls.%lu.dmp", s_DumpDir,
                                 slash != nullptr ? slash + 1 : s_Job.Module, ::GetCurrentProcessId());
            (void)::CreateDirectoryW(s_DumpDir, nullptr);
            (void)::_snwprintf_s(s_Job.Command, _TRUNCATE, L"\"%ls\" %ls%lu,%lu,%p \"%ls\"", s_Job.Module, kDumperFlag.data(),
                                 ::GetCurrentProcessId(), s_Job.ThreadId, static_cast<void*>(s_Job.Exception), s_Job.Path);

            s_Job.Startup.cb = sizeof(s_Job.Startup);
            if (::CreateProcessW(s_Job.Module, s_Job.Command, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                                 &s_Job.Startup, &s_Job.Dumper))
            {
                if (::WaitForSingleObject(s_Job.Dumper.hProcess, 60'000) != WAIT_OBJECT_0)
                    (void)::TerminateProcess(s_Job.Dumper.hProcess, ERROR_TIMEOUT);
                (void)::WaitForSingleObject(s_Job.Dumper.hProcess, 5'000);
                (void)::GetExitCodeProcess(s_Job.Dumper.hProcess, &error);
                ::CloseHandle(s_Job.Dumper.hThread);
                ::CloseHandle(s_Job.Dumper.hProcess);
            }
            else
            {
                error = ::GetLastError();
            }
        }

        const DWORD code = s_Job.Exception->ExceptionRecord->ExceptionCode;
        if (error == ERROR_SUCCESS)
            (void)::_snprintf_s(s_Job.Message, _TRUNCATE, "[ CRASH DUMP ] exception 0x%08lX on thread %lu: %ls\n", code,
                                s_Job.ThreadId, s_Job.Path);
        else
            (void)::_snprintf_s(s_Job.Message, _TRUNCATE,
                                "[ CRASH DUMP ] exception 0x%08lX on thread %lu: NOT WRITTEN to '%ls' (error %lu)\n", code,
                                s_Job.ThreadId, s_Job.Path, error);
        WriteStderr(s_Job.Message);
        s_DumpWritten.store(error == ERROR_SUCCESS);
        return 0;
    }

    bool WriteDumpOnce(EXCEPTION_POINTERS* exception, DWORD crashedThread) noexcept
    {
        // A death test's child is meant to die; gtest reports it.
        if (std::wcsstr(::GetCommandLineW(), L"--gtest_internal_run_death_test") != nullptr)
            return false;

        const DWORD self = ::GetCurrentThreadId();
        DWORD owner = 0;
        if (!s_DumpThread.compare_exchange_strong(owner, self))
        {
            // One dump per process. Another thread's: let it finish before this one
            // ends the process. This thread's own: the dump is written, or crashed.
            for (int i = 0; owner != self && !s_DumpDone.load() && i < 600; ++i)
                ::Sleep(100);
            // An elapsed wait does not say that the write failed.
            if (!s_DumpDone.load() && !s_DumpWritten.load())
                WriteStderr(owner == self ? "[ CRASH DUMP ] NOT WRITTEN: the thread writing it crashed\n"
                                          : "[ CRASH DUMP ] timed out: another thread's dump was not finished after 60 s\n");
            return s_DumpWritten.load();
        }

        s_Job.Exception = exception;
        s_Job.ThreadId = crashedThread;
        // A stack overflow left this thread little stack; borrow another's.
        // Only then: a new thread needs the loader lock, which a crash may hold.
        HANDLE helper = nullptr;
        if (self == crashedThread && exception->ExceptionRecord->ExceptionCode == EXCEPTION_STACK_OVERFLOW)
        {
            // First, and with next to no stack: if the rest dies, the output says of what.
            WriteStderr("[ CRASH DUMP ] stack overflow; without another line here no dump was written\n");
            helper = ::CreateThread(nullptr, 0, RunDumpJob, nullptr, 0, nullptr);
        }
        if (helper != nullptr)
        {
            if (::WaitForSingleObject(helper, 90'000) != WAIT_OBJECT_0 && !s_DumpWritten.load())
                WriteStderr("[ CRASH DUMP ] timed out: the dump was not finished after 90 s\n");
            ::CloseHandle(helper);
        }
        else
        {
            (void)RunDumpJob(nullptr);
        }
        s_DumpDone.store(true);
        return s_DumpWritten.load();
    }

    LONG WINAPI OnUnhandledException(EXCEPTION_POINTERS* exception)
    {
        (void)WriteDumpOnce(exception, ::GetCurrentThreadId());
        // The CRT's filter turns a C++ exception into std::terminate, and
        // AddressSanitizer's writes its report and ends the process.
        if (s_PreviousFilter != nullptr)
        {
            if (const LONG action = s_PreviousFilter(exception); action != EXCEPTION_CONTINUE_SEARCH)
                return action;
        }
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
        (void)WriteDumpOnce(&exception, ::GetCurrentThreadId());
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
        ReadCommandLine();
        // Also links the callback that does this for every other thread.
        if (!OloEngine::CrashReporterPlatform::KeepStackForCrashHandler())
            WriteStderr("[ CRASH DUMP ] no stack kept for the crash handler: a stack overflow may leave no dump\n");
        // The engine's own assert box. The test mains turn it off too, but only
        // after start-up, and the fuzzers have no main of their own.
        OloEngine::SetAssertDialogsEnabled(false);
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

bool OloEngine::Tests::CrashDialogGuard::WriteDump(void* exceptionPointers, unsigned long crashedThreadId)
{
    return exceptionPointers != nullptr &&
           WriteDumpOnce(static_cast<EXCEPTION_POINTERS*>(exceptionPointers), crashedThreadId);
}

// The compiler's segment runs before the library's and every ordinary one.
#ifdef _MSC_VER
#pragma warning(disable : 4074) // initializers put in compiler reserved initialization area
#endif
#pragma init_seg(compiler)
[[maybe_unused]] const bool s_Installed = Install();

#endif // _WIN32
