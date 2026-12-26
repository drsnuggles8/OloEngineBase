// Windows implementation of CrashReporterPlatform.
// Owns all SEH / DbgHelp interaction; links against DbgHelp.lib.

#include "OloEnginePCH.h"
#include "OloEngine/Debug/CrashReporterPlatform.h"

#ifdef OLO_PLATFORM_WINDOWS

#include "OloEngine/Core/Log.h"

#include <atomic>
#include <exception>
#include <memory>
#include <sstream>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <DbgHelp.h>

namespace OloEngine::CrashReporterPlatform
{
    namespace
    {
        // Filter + terminate handlers are installed once from the main thread before
        // any worker threads start, and uninstalled after they've all joined, so the
        // pointers themselves are effectively const during multi-threaded execution.
        // The user callback can be swapped at runtime, so it is stored atomically to
        // avoid torn reads on platforms where pointer stores aren't inherently atomic.
        LPTOP_LEVEL_EXCEPTION_FILTER s_PreviousFilter = nullptr;
        std::terminate_handler s_PreviousTerminateHandler = nullptr;
        std::atomic<WriteCrashReportFn> s_WriteCrashReport{ nullptr };
        std::atomic<MiniDumpWriterFn> s_MiniDumpWriter{ nullptr };

        // A stack overflow is reported by another thread than the one that crashed.
        struct OverflowReport
        {
            EXCEPTION_POINTERS* Exception;
            DWORD CrashedThread;
        };
        // The process's one overflow report, with its own copy of the exception. Static,
        // not on the crashed thread's stack: that thread stops waiting after a while,
        // and the reporting one may only then start to read it.
        OverflowReport s_OverflowReport{};
        EXCEPTION_RECORD s_OverflowRecord{};
        CONTEXT s_OverflowContext{};
        EXCEPTION_POINTERS s_OverflowPointers{ &s_OverflowRecord, &s_OverflowContext };
        std::atomic<bool> s_OverflowReported{ false };
        // Set in the reporting thread only, so concurrent crashes cannot mix them up.
        thread_local DWORD t_CrashedThread = 0;

        const char* ExceptionCodeToString(DWORD code)
        {
            switch (code)
            {
                case EXCEPTION_ACCESS_VIOLATION:
                    return "EXCEPTION_ACCESS_VIOLATION";
                case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
                    return "EXCEPTION_ARRAY_BOUNDS_EXCEEDED";
                case EXCEPTION_BREAKPOINT:
                    return "EXCEPTION_BREAKPOINT";
                case EXCEPTION_DATATYPE_MISALIGNMENT:
                    return "EXCEPTION_DATATYPE_MISALIGNMENT";
                case EXCEPTION_FLT_DENORMAL_OPERAND:
                    return "EXCEPTION_FLT_DENORMAL_OPERAND";
                case EXCEPTION_FLT_DIVIDE_BY_ZERO:
                    return "EXCEPTION_FLT_DIVIDE_BY_ZERO";
                case EXCEPTION_FLT_INEXACT_RESULT:
                    return "EXCEPTION_FLT_INEXACT_RESULT";
                case EXCEPTION_FLT_INVALID_OPERATION:
                    return "EXCEPTION_FLT_INVALID_OPERATION";
                case EXCEPTION_FLT_OVERFLOW:
                    return "EXCEPTION_FLT_OVERFLOW";
                case EXCEPTION_FLT_STACK_CHECK:
                    return "EXCEPTION_FLT_STACK_CHECK";
                case EXCEPTION_FLT_UNDERFLOW:
                    return "EXCEPTION_FLT_UNDERFLOW";
                case EXCEPTION_ILLEGAL_INSTRUCTION:
                    return "EXCEPTION_ILLEGAL_INSTRUCTION";
                case EXCEPTION_IN_PAGE_ERROR:
                    return "EXCEPTION_IN_PAGE_ERROR";
                case EXCEPTION_INT_DIVIDE_BY_ZERO:
                    return "EXCEPTION_INT_DIVIDE_BY_ZERO";
                case EXCEPTION_INT_OVERFLOW:
                    return "EXCEPTION_INT_OVERFLOW";
                case EXCEPTION_INVALID_DISPOSITION:
                    return "EXCEPTION_INVALID_DISPOSITION";
                case EXCEPTION_NONCONTINUABLE_EXCEPTION:
                    return "EXCEPTION_NONCONTINUABLE_EXCEPTION";
                case EXCEPTION_PRIV_INSTRUCTION:
                    return "EXCEPTION_PRIV_INSTRUCTION";
                case EXCEPTION_SINGLE_STEP:
                    return "EXCEPTION_SINGLE_STEP";
                case EXCEPTION_STACK_OVERFLOW:
                    return "EXCEPTION_STACK_OVERFLOW";
                default:
                    return "UNKNOWN_EXCEPTION";
            }
        }

        void ReportUnhandledException(EXCEPTION_POINTERS* exceptionPointers)
        {
            // Before the first allocation: the crash may have happened inside one, and
            // the text below would then wait for its lock. WriteMiniDump's later call
            // finds the dump written.
            if (const auto writer = s_MiniDumpWriter.load(std::memory_order_acquire))
            {
                (void)writer(exceptionPointers, t_CrashedThread != 0 ? t_CrashedThread : GetCurrentThreadId());
            }

            const DWORD code = exceptionPointers->ExceptionRecord->ExceptionCode;
            std::string detail;
            if (code == EXCEPTION_ACCESS_VIOLATION && exceptionPointers->ExceptionRecord->NumberParameters >= 2)
            {
                auto accessType = exceptionPointers->ExceptionRecord->ExceptionInformation[0];
                auto address = exceptionPointers->ExceptionRecord->ExceptionInformation[1];
                detail = fmt::format("{} at address 0x{:016X} ({})",
                                     ExceptionCodeToString(code),
                                     address,
                                     accessType == 0 ? "read" : (accessType == 1 ? "write" : "execute"));
            }
            else
            {
                detail = fmt::format("{} (code 0x{:08X})", ExceptionCodeToString(code), code);
            }

            if (auto Cb = s_WriteCrashReport.load(std::memory_order_acquire))
            {
                Cb("Windows SEH Exception", detail, exceptionPointers);
            }
        }

        DWORD WINAPI ReportOverflowThread(void* parameter)
        {
            const auto* const report = static_cast<const OverflowReport*>(parameter);
            t_CrashedThread = report->CrashedThread;
            ReportUnhandledException(report->Exception);
            return 0;
        }

        LONG WINAPI UnhandledExceptionHandler(EXCEPTION_POINTERS* exceptionPointers)
        {
            const DWORD code = exceptionPointers->ExceptionRecord->ExceptionCode;

            // Skip breakpoints in debug builds
            if (code == EXCEPTION_BREAKPOINT || code == EXCEPTION_SINGLE_STEP)
            {
                if (s_PreviousFilter)
                {
                    return s_PreviousFilter(exceptionPointers);
                }
                return EXCEPTION_CONTINUE_SEARCH;
            }

            if (code == EXCEPTION_STACK_OVERFLOW)
            {
                // This thread has only kCrashHandlerStackBytes left, and the crash callback
                // may need more: the report would fault again and be lost. Another thread
                // writes it. The wait is bounded, because that thread needs the loader
                // lock to start and this one may hold it; interactively it also covers
                // the crash dialog, which the user closes.
                if (!s_OverflowReported.exchange(true, std::memory_order_acq_rel))
                {
                    s_OverflowRecord = *exceptionPointers->ExceptionRecord;
                    s_OverflowContext = *exceptionPointers->ContextRecord;
                    s_OverflowReport = { &s_OverflowPointers, GetCurrentThreadId() };
                    if (const HANDLE reporter = CreateThread(nullptr, 0, ReportOverflowThread, &s_OverflowReport, 0, nullptr))
                    {
                        constexpr DWORD kReportTimeoutMs = 30'000;
                        WaitForSingleObject(reporter, kReportTimeoutMs);
                        CloseHandle(reporter);
                    }
                }
            }
            else
            {
                ReportUnhandledException(exceptionPointers);
            }

            // Chain to the previous handler if one existed
            if (s_PreviousFilter)
            {
                return s_PreviousFilter(exceptionPointers);
            }

            return EXCEPTION_EXECUTE_HANDLER;
        }

        [[noreturn]] void TerminateHandler()
        {
            std::string detail = "std::terminate() called";

            // Try to get info from a current exception
            if (auto eptr = std::current_exception())
            {
                try
                {
                    std::rethrow_exception(eptr);
                }
                catch (const std::exception& e)
                {
                    detail = fmt::format("std::terminate() with exception: {}", e.what());
                }
                catch (...)
                {
                    detail = "std::terminate() with unknown exception type";
                }
            }

            if (auto Cb = s_WriteCrashReport.load(std::memory_order_acquire))
            {
                Cb("std::terminate", detail, nullptr);
            }

            // Call the previous terminate handler if one was installed.
            // If it returns (which it should not per the std::terminate contract),
            // we fall through to std::abort() to guarantee [[noreturn]].
            if (s_PreviousTerminateHandler)
            {
                s_PreviousTerminateHandler();
            }
            std::abort();
        }

        // Runs in every thread before its entry point, whoever created it, and in the
        // main thread before the first static initialiser.
        void NTAPI OnThreadStart(void*, DWORD reason, void*)
        {
            if (reason == DLL_PROCESS_ATTACH || reason == DLL_THREAD_ATTACH)
                (void)KeepStackForCrashHandler();
        }
    } // namespace

    bool KeepStackForCrashHandler()
    {
        ULONG bytes = kCrashHandlerStackBytes;
        return SetThreadStackGuarantee(&bytes) != FALSE;
    }

    void InstallHandlers(WriteCrashReportFn callback)
    {
        s_WriteCrashReport.store(callback, std::memory_order_release);
        s_PreviousFilter = SetUnhandledExceptionFilter(UnhandledExceptionHandler);
        s_PreviousTerminateHandler = std::set_terminate(TerminateHandler);
    }

    void UninstallHandlers()
    {
        SetUnhandledExceptionFilter(s_PreviousFilter);
        s_PreviousFilter = nullptr;
        std::set_terminate(s_PreviousTerminateHandler);
        s_PreviousTerminateHandler = nullptr;
        s_WriteCrashReport.store(nullptr, std::memory_order_release);
    }

    void SetMiniDumpWriter(MiniDumpWriterFn writer)
    {
        s_MiniDumpWriter.store(writer, std::memory_order_release);
    }

    bool WriteMiniDump(const std::filesystem::path& dumpPath, void* platformContext)
    {
        const DWORD crashedThread = t_CrashedThread != 0 ? t_CrashedThread : GetCurrentThreadId();
        if (const auto writer = s_MiniDumpWriter.load(std::memory_order_acquire))
        {
            return writer(platformContext, crashedThread);
        }

        auto* exceptionPointers = static_cast<EXCEPTION_POINTERS*>(platformContext);

        const HANDLE rawFile = CreateFileW(
            dumpPath.c_str(),
            GENERIC_WRITE, 0, nullptr,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);

        if (rawFile == INVALID_HANDLE_VALUE)
        {
            return false;
        }

        // RAII guard so the Win32 HANDLE is always closed, even on early returns.
        struct HandleCloser
        {
            void operator()(HANDLE h) const noexcept
            {
                if (h && h != INVALID_HANDLE_VALUE)
                {
                    ::CloseHandle(h);
                }
            }
        };
        std::unique_ptr<void, HandleCloser> hFileGuard(rawFile);
        const HANDLE hFile = hFileGuard.get();

        MINIDUMP_EXCEPTION_INFORMATION mdei{};
        mdei.ThreadId = crashedThread;
        mdei.ExceptionPointers = exceptionPointers;
        mdei.ClientPointers = FALSE;

        // MiniDumpWithDataSegs gives us global variables which is useful for debugging
        const auto dumpType = static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithDataSegs | MiniDumpWithThreadInfo);

        BOOL dumpResult = MiniDumpWriteDump(
            GetCurrentProcess(),
            GetCurrentProcessId(),
            hFile,
            dumpType,
            exceptionPointers ? &mdei : nullptr,
            nullptr, nullptr);

        if (dumpResult == FALSE)
        {
            // Log failure — disk full, permissions, etc.
            DWORD err = GetLastError();
            OutputDebugStringA(("[CrashReporter] MiniDumpWriteDump failed, error: " + std::to_string(err) + "\n").c_str());
        }

        return dumpResult != FALSE;
    }

    std::string CollectSystemInfo()
    {
        std::ostringstream info;

        // OS version
        OSVERSIONINFOEXW osvi{};
        osvi.dwOSVersionInfoSize = sizeof(osvi);

        // RtlGetVersion is always available and not subject to the manifest-based lies of GetVersionEx
        using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
        if (auto* const ntdll = GetModuleHandleW(L"ntdll.dll"))
        {
            if (auto const rtlGetVersion = reinterpret_cast<RtlGetVersionFn>( // NOLINT
                    GetProcAddress(ntdll, "RtlGetVersion")))
            {
                rtlGetVersion(reinterpret_cast<PRTL_OSVERSIONINFOW>(&osvi)); // NOLINT
            }
        }
        info << "OS: Windows " << osvi.dwMajorVersion << "." << osvi.dwMinorVersion
             << " (Build " << osvi.dwBuildNumber << ")\n";

        // CPU
        SYSTEM_INFO si{};
        GetNativeSystemInfo(&si);
        info << "CPU: " << si.dwNumberOfProcessors << " logical processors\n";
        info << "CPU Architecture: ";
        switch (si.wProcessorArchitecture)
        {
            case PROCESSOR_ARCHITECTURE_AMD64:
                info << "x64";
                break;
            case PROCESSOR_ARCHITECTURE_ARM64:
                info << "ARM64";
                break;
            default:
                info << "other (" << si.wProcessorArchitecture << ")";
                break;
        }
        info << "\n";

        // Memory
        MEMORYSTATUSEX memStatus{};
        memStatus.dwLength = sizeof(memStatus);
        if (GlobalMemoryStatusEx(&memStatus))
        {
            info << "Physical Memory: " << (memStatus.ullTotalPhys / (1024 * 1024)) << " MB total, "
                 << (memStatus.ullAvailPhys / (1024 * 1024)) << " MB available\n";
            info << "Virtual Memory:  " << (memStatus.ullTotalVirtual / (1024 * 1024)) << " MB total, "
                 << (memStatus.ullAvailVirtual / (1024 * 1024)) << " MB available\n";
        }

        return info.str();
    }

    void ShowCrashDialog(const std::string& title, const std::string& message, bool isHeadless)
    {
        if (isHeadless)
        {
            return;
        }
        MessageBoxA(nullptr, message.c_str(), title.c_str(), MB_OK | MB_ICONERROR | MB_TASKMODAL);
    }

    void EmitToDebugOutput(const std::string& message)
    {
        OutputDebugStringA(message.c_str());
    }

} // namespace OloEngine::CrashReporterPlatform

// The linker collects .CRT$XL* into the program's TLS callbacks. The two symbols are
// named to the linker because nothing in the program refers to them.
#pragma comment(linker, "/INCLUDE:_tls_used")
#pragma comment(linker, "/INCLUDE:OloCrashHandlerStackTlsCallback")
#pragma section(".CRT$XLO", long, read)
extern "C" __declspec(allocate(".CRT$XLO")) const PIMAGE_TLS_CALLBACK OloCrashHandlerStackTlsCallback =
    OloEngine::CrashReporterPlatform::OnThreadStart;

#endif // OLO_PLATFORM_WINDOWS
