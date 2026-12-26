// OLO_TEST_LAYER: plumbing

// CrashDialogGuard.cpp, observed from outside: a child of this binary that
// aborts, fails a CRT assert or throws in a worker thread opens no window,
// writes its dump and exits as a failure. Built into every test executable that
// links gtest, so each one proves its own guard.
//
// The child runs on a desktop of its own. A box it should not open is then seen
// by this test and by nobody else, and the control below can open one on purpose.

#ifdef _WIN32

#include "OloEngine/Core/Log.h"
#include "OloEngine/Debug/CrashReporterPlatform.h"
#include "TestProcessLaunch.h"

#include <gtest/gtest.h>

#include <crtdbg.h>
#include <malloc.h>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(__SANITIZE_ADDRESS__)
#define OLO_CRASH_PROBE_ASAN
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define OLO_CRASH_PROBE_ASAN
#endif
#endif

namespace
{
    constexpr const char* kProbeVariable = "OLO_CRASH_PROBE";

    // getenv, not a flag: the static probe runs before any command line is parsed.
    std::string RequestedProbe()
    {
        const char* const value = std::getenv(kProbeVariable);
        return value != nullptr ? value : "";
    }

    // Never returns: every call keeps a frame alive until the stack is gone.
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winfinite-recursion"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4717) // recursive on all control paths
#endif
    int Recurse(int depth)
    {
        volatile char frame[1024] = {};
        frame[depth % 1024] = 1;
        return Recurse(depth + 1) + frame[0];
    }
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

    // More than an overflow leaves without KeepStackForCrashHandler (11 to 12 KiB on
    // an i7-14700KF), less than it leaves with it.
    constexpr std::size_t kHandlerStackUsed = 24 * 1024;
    static_assert(kHandlerStackUsed < OloEngine::CrashReporterPlatform::kCrashHandlerStackBytes / 2);
    LPTOP_LEVEL_EXCEPTION_FILTER s_RealFilter = nullptr;

    // A machine on which Windows or another handler takes more of that stack before
    // the guard's filter runs.
    LONG WINAPI HungryFilter(EXCEPTION_POINTERS* exception)
    {
        // Sized at run time: clang shrinks a constant array to the bytes it sees touched.
        static volatile std::size_t s_Size = kHandlerStackUsed;
        const std::size_t size = s_Size;
        auto* const used = static_cast<volatile char*>(_alloca(size));
        for (std::size_t i = size; i > 0; i -= 1024)
            used[i - 1] = 1;
        return s_RealFilter(exception);
    }

    void RunProbe(std::string_view probe)
    {
        if (probe == "abort")
            std::abort();
#ifdef _DEBUG
        if (probe == "assert")
            _ASSERTE(!"the crash probe's assert");
        if (probe == "error")
            (void)_CrtDbgReport(_CRT_ERROR, nullptr, 0, nullptr, "the crash probe's error");
#endif
        if (probe == "engine-assert")
        {
            // OLO_CORE_ASSERT spelled out: this target compiles the macro away.
            OloEngine::Log::PrintAssertMessage(OloEngine::Log::Type::Core, "Assertion Failed", "the crash probe's engine assert");
            __debugbreak();
        }
        if (probe == "throw")
            std::thread([]
                        { throw std::runtime_error("the crash probe's exception"); })
                .join();
        if (probe == "fault")
            std::thread([]
                        { *static_cast<volatile int*>(nullptr) = 1; })
                .join();
        if (probe == "overflow-hungry")
            s_RealFilter = ::SetUnhandledExceptionFilter(HungryFilter);
        if (probe == "overflow" || probe == "overflow-hungry")
            std::thread([]
                        { (void)Recurse(1); })
                .join();
        if (probe == "box")
            ::MessageBoxW(nullptr, L"the crash probe's box", L"crash probe", MB_OK);
    }

    // The same probes from a static initialiser, long before main().
    [[maybe_unused]] const bool s_StaticProbe = []
    {
        constexpr std::string_view kPrefix = "static-";
        if (const std::string probe = RequestedProbe(); probe.starts_with(kPrefix))
            RunProbe(std::string_view(probe).substr(kPrefix.size()));
        return true;
    }();

    struct Outcome
    {
        bool Launched = false;
        bool TimedOut = false;
        DWORD ExitCode = 0;
        std::string Window; // class and title of the first visible window, empty for none
        std::vector<std::filesystem::path> Dumps;
        std::string Output;
    };

    struct WindowSearch
    {
        std::wstring Program;
        std::string Found;
    };

    std::wstring ProgramOf(DWORD processId)
    {
        std::wstring path(1024, L'\0');
        auto length = static_cast<DWORD>(path.size());
        const HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
        if (process == nullptr || !::QueryFullProcessImageNameW(process, 0, path.data(), &length))
            length = 0;
        if (process != nullptr)
            ::CloseHandle(process);
        path.resize(length);
        return path;
    }

    // Any window of this program counts, whichever process has it: the child starts
    // a second one to write its dump. Windows puts windows of its own on a desktop.

    BOOL CALLBACK FindVisibleWindow(HWND window, LPARAM parameter)
    {
        auto& search = *reinterpret_cast<WindowSearch*>(parameter);
        DWORD processId = 0;
        ::GetWindowThreadProcessId(window, &processId);
        if (!::IsWindowVisible(window) || ProgramOf(processId) != search.Program)
            return TRUE;
        char className[128] = {};
        char title[256] = {};
        ::GetClassNameA(window, className, static_cast<int>(std::size(className)));
        ::GetWindowTextA(window, title, static_cast<int>(std::size(title)));
        search.Found = std::string(className) + " '" + title + "'";
        return FALSE;
    }

    struct HandleCloser
    {
        void operator()(HANDLE handle) const
        {
            if (handle != INVALID_HANDLE_VALUE)
                ::CloseHandle(handle);
        }
    };
    struct DesktopCloser
    {
        void operator()(HDESK desktop) const
        {
            ::CloseDesktop(desktop);
        }
    };
    using UniqueHandle = std::unique_ptr<void, HandleCloser>;
    using UniqueDesktop = std::unique_ptr<std::remove_pointer_t<HDESK>, DesktopCloser>;

    // A fresh directory under the system's temporary one, removed at the end.
    class ScopedDirectory
    {
      public:
        explicit ScopedDirectory(const std::string& name)
            : Path(std::filesystem::path(::testing::TempDir()) / name)
        {
            std::error_code ec;
            std::filesystem::remove_all(Path, ec);
            std::filesystem::create_directories(Path);
        }
        ~ScopedDirectory()
        {
            std::error_code ec;
            std::filesystem::remove_all(Path, ec);
        }
        ScopedDirectory(const ScopedDirectory&) = delete;
        ScopedDirectory& operator=(const ScopedDirectory&) = delete;

        const std::filesystem::path Path;
    };

    // An environment variable for the guard's lifetime, for the child to inherit.
    class ScopedVariable
    {
      public:
        ScopedVariable(const char* name, const std::string& value)
            : m_Name(name)
        {
            if (const char* const previous = std::getenv(name); previous != nullptr)
                m_Previous = previous;
            ::_putenv_s(name, value.c_str());
        }
        ~ScopedVariable()
        {
            ::_putenv_s(m_Name, m_Previous.c_str()); // empty removes it
        }
        ScopedVariable(const ScopedVariable&) = delete;
        ScopedVariable& operator=(const ScopedVariable&) = delete;

      private:
        const char* m_Name;
        std::string m_Previous;
    };

    // Run this binary with one probe on a private desktop until it exits, opens a
    // window or times out.
    Outcome RunChild(const std::string& probe)
    {
        Outcome outcome;
        const std::string tag = std::to_string(::GetCurrentProcessId()) + "_" + probe;
        const ScopedDirectory scratch("OloCrashProbe_" + tag);
        const std::filesystem::path& directory = scratch.Path;
        const std::string workingDirectory = directory.string(); // the child's log lands here

        const std::string desktopName = "OloCrashProbe_" + tag;
        const UniqueDesktop desktop(::CreateDesktopA(desktopName.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr));
        if (!desktop)
        {
            outcome.Output = "CreateDesktopA failed: " + std::to_string(::GetLastError());
            return outcome;
        }

        char self[MAX_PATH] = {};
        ::GetModuleFileNameA(nullptr, self, MAX_PATH);
        std::string command = "\"" + std::string(self) + "\" --gtest_filter=CrashDialogGuardProbe.Runs";
        command += " \"--olo-crash-dump-dir=" + (directory / "nested" / "dumps").string() + "\"";

        SECURITY_ATTRIBUTES inherit{ sizeof(inherit), nullptr, TRUE };
        const std::filesystem::path outputPath = directory / "output.txt";
        UniqueHandle output(::CreateFileW(outputPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                                          CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));

        // One job for the child and the process that writes its dump: neither outlives
        // this call, also when this process is killed. The child starts inside it.
        const UniqueHandle job(::CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        HANDLE jobs[] = { job.get() };
        alignas(std::max_align_t) std::byte attributeStorage[256] = {};
        SIZE_T attributeSize = sizeof(attributeStorage);
        auto* const attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeStorage);
        if (!job || !::SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)) ||
            !::InitializeProcThreadAttributeList(attributes, 1, 0, &attributeSize) ||
            !::UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, static_cast<void*>(jobs), sizeof(jobs),
                                         nullptr, nullptr))
        {
            outcome.Output = "the child's job object failed: " + std::to_string(::GetLastError());
            return outcome;
        }

        STARTUPINFOEXA startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.lpDesktop = const_cast<char*>(desktopName.c_str());
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdOutput = output.get();
        startup.StartupInfo.hStdError = output.get();
        startup.lpAttributeList = attributes;
        PROCESS_INFORMATION child{};
        {
            const OloEngine::Tests::ScopedWithoutGTestSharding noSharding; // the child's filter names one case
            const ScopedVariable environment(kProbeVariable, probe);
            // A static probe opens the engine's log before main() can choose its own.
            const ScopedVariable logFile("OLO_LOG_FILE", (directory / "engine.log").string());
            if (!::CreateProcessA(nullptr, command.data(), nullptr, nullptr, TRUE,
                                  CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, workingDirectory.c_str(),
                                  &startup.StartupInfo, &child))
            {
                outcome.Output = "CreateProcessA failed: " + std::to_string(::GetLastError());
                return outcome;
            }
        }
        const UniqueHandle process(child.hProcess);
        const UniqueHandle thread(child.hThread);
        outcome.Launched = true;

        const ULONGLONG deadline = ::GetTickCount64() + 180'000;
        while (::WaitForSingleObject(process.get(), 20) == WAIT_TIMEOUT)
        {
            WindowSearch search{ ProgramOf(::GetCurrentProcessId()), {} };
            ::EnumDesktopWindows(desktop.get(), FindVisibleWindow, reinterpret_cast<LPARAM>(&search));
            outcome.Window = search.Found;
            outcome.TimedOut = ::GetTickCount64() > deadline;
            if (!outcome.Window.empty() || outcome.TimedOut)
            {
                ::TerminateJobObject(job.get(), 99);
                ::WaitForSingleObject(process.get(), 10'000);
                break;
            }
        }
        ::GetExitCodeProcess(process.get(), &outcome.ExitCode);
        output.reset();

        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(directory / "nested" / "dumps", ec))
        {
            std::ifstream file(entry.path(), std::ios::binary);
            char signature[4] = {};
            if (file.read(signature, sizeof(signature)) && std::string_view(signature, 4) == "MDMP")
                outcome.Dumps.push_back(entry.path().filename());
        }
        outcome.Output = OloEngine::Tests::ReadCapturedOutput(outputPath);
        return outcome;
    }

    void ExpectSilentFailure(const std::string& probe, DWORD exitCode)
    {
        SCOPED_TRACE("probe " + probe);
        const Outcome outcome = RunChild(probe);
        ASSERT_TRUE(outcome.Launched) << outcome.Output;
        EXPECT_EQ(outcome.Window, "") << "the crashed child opened a window\n"
                                      << outcome.Output;
        EXPECT_FALSE(outcome.TimedOut) << outcome.Output;
        EXPECT_EQ(outcome.ExitCode, exitCode) << outcome.Output;
        char self[MAX_PATH] = {};
        ::GetModuleFileNameA(nullptr, self, MAX_PATH);
        const std::string prefix = std::filesystem::path(self).filename().string() + ".";
        EXPECT_TRUE(std::ranges::any_of(outcome.Dumps, [&](const std::filesystem::path& dump)
                                        { return dump.string().starts_with(prefix); }))
            << "no minidump from the guard\n"
            << outcome.Output;
    }

    constexpr DWORD kAbortExitCode = 3;
} // namespace

// Runs only as the child of the cases below.
TEST(CrashDialogGuardProbe, Runs)
{
    const std::string probe = RequestedProbe();
    if (probe.empty())
        GTEST_SKIP() << "runs only in the child CrashDialogGuard.* launches (it crashes)";
    RunProbe(probe);
}

// The control: without it, "no window" could mean the watcher sees none.
TEST(CrashDialogGuard, TheWatcherSeesABoxTheChildOpens)
{
    const Outcome outcome = RunChild("static-box");
    ASSERT_TRUE(outcome.Launched) << outcome.Output;
    EXPECT_NE(outcome.Window.find("crash probe"), std::string::npos) << "found: " << outcome.Window << "\n"
                                                                     << outcome.Output;
}

TEST(CrashDialogGuard, AnAbortOpensNoWindow)
{
    ExpectSilentFailure("abort", kAbortExitCode);
    ExpectSilentFailure("static-abort", kAbortExitCode);
}

TEST(CrashDialogGuard, AFailedCrtAssertOpensNoWindowAndFailsTheRun)
{
#ifdef _DEBUG
    ExpectSilentFailure("assert", kAbortExitCode);
    ExpectSilentFailure("static-assert", kAbortExitCode);
    ExpectSilentFailure("error", kAbortExitCode);
    ExpectSilentFailure("static-error", kAbortExitCode);
#else
    GTEST_SKIP() << "the CRT's asserts exist only in a Debug build";
#endif
}

TEST(CrashDialogGuard, AFailedEngineAssertOpensNoWindow)
{
    ExpectSilentFailure("engine-assert", EXCEPTION_BREAKPOINT);
    ExpectSilentFailure("static-engine-assert", EXCEPTION_BREAKPOINT);
}

TEST(CrashDialogGuard, AnExceptionInAWorkerThreadOpensNoWindow)
{
    ExpectSilentFailure("throw", kAbortExitCode);
    ExpectSilentFailure("static-throw", kAbortExitCode);
}

TEST(CrashDialogGuard, AFaultInAWorkerThreadOpensNoWindow)
{
#ifdef OLO_CRASH_PROBE_ASAN
    GTEST_SKIP() << "AddressSanitizer reports the fault and ends the process itself";
#else
    ExpectSilentFailure("fault", EXCEPTION_ACCESS_VIOLATION);
    ExpectSilentFailure("overflow", EXCEPTION_STACK_OVERFLOW);
#endif
}

// #2255: an overflowed thread had too little stack left to start the dump, on some
// machines and not on others, and the process ended without a dump or a word.
TEST(CrashDialogGuard, AStackOverflowLeavesTheCrashHandlerRoom)
{
    const auto kept = []
    {
        ULONG bytes = 0; // zero reads the value
        return ::SetThreadStackGuarantee(&bytes) != FALSE ? bytes : 0;
    };
    EXPECT_GE(kept(), OloEngine::CrashReporterPlatform::kCrashHandlerStackBytes) << "the main thread";
    ULONG inWorker = 0;
    std::thread([&]
                { inWorker = kept(); })
        .join();
    EXPECT_GE(inWorker, OloEngine::CrashReporterPlatform::kCrashHandlerStackBytes) << "a worker thread";
#ifndef OLO_CRASH_PROBE_ASAN
    ExpectSilentFailure("overflow-hungry", EXCEPTION_STACK_OVERFLOW);
#endif
}

#endif // _WIN32
