// =============================================================================
// PreCommitToolingSmokeTest.cpp
//
// The pre-commit hook config (per CLAUDE.md) runs Python tooling on every
// commit, including `OloEngine/tests/scripts/generate_test_catalogue.py`.
// A syntax error in any of those scripts blocks every developer's commits
// until someone notices and fixes it — a high-friction failure mode that
// hits the whole team at once.
//
// What this test does
// -------------------
//   For every `.py` file under `OloEngine/tests/scripts/`:
//     Invoke `python -m py_compile <file>`. py_compile parses the source
//     to bytecode without executing it. A non-zero exit code means a
//     syntax error. Imports are not executed by py_compile.
//
// Why a runtime test instead of a pre-commit-time check
// -----------------------------------------------------
//   The pre-commit hook config covers the catalogue-in-sync check but
//   doesn't currently lint the scripts themselves. Adding a hook that
//   runs py_compile is a separate change; this runtime test gives us
//   the safety net immediately and surfaces failures in CI alongside
//   the rest of the suite.
//
// If `python` isn't on PATH the test SKIPs rather than fails — CI
// without Python is a legitimate (if unusual) configuration.
// =============================================================================

#include "OloEnginePCH.h"

#include <gtest/gtest.h>
#include "TestTempDir.h"
#include "TestPaths.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <cerrno>
#include <spawn.h>
#include <sys/wait.h>
extern char** environ;
#endif

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;

        // Repo root: OLO_TEST_EDITOR_ROOT points at OloEditor/; the
        // parent is the repo root.
        fs::path RepoRoot()
        {
            return fs::path{ OLO_TEST_EDITOR_ROOT }.parent_path();
        }

        // Probe a Python interpreter. Tries `python`, `python3`, then
        // `py -3` (the Windows launcher). Returns the working invocation
        // string, or empty if none found.
        template<typename RunCommand>
        std::string FindPythonInterpreter(RunCommand&& runCommand)
        {
            const std::array<const char*, 3> candidates{
                "python",
                "python3",
                "py -3",
            };
            for (const auto& cmd : candidates)
            {
                // Redirect output so we don't spam stderr. On Windows
                // `2>nul` works for both cmd and PowerShell; on POSIX
                // `2>/dev/null` works. `> nul` on Windows, `> /dev/null`
                // elsewhere — `2>&1` then redirect-to-file is portable
                // but adds files. We accept the stderr noise for the
                // probe; if the interpreter isn't there, the noise is
                // a single "command not found" line.
                std::string probeCmd = std::string{ cmd } +
                                       " -c \"import sys; sys.exit(sys.version_info[0] != 3)\"";
#ifdef _WIN32
                probeCmd += " >NUL 2>&1";
#else
                probeCmd += " >/dev/null 2>&1";
#endif
                const int rc = runCommand(probeCmd.c_str());
                if (rc == 0)
                {
                    return cmd;
                }
            }
            return {};
        }
        // Run `argv` directly, without a shell, and return its exit code (-1 when
        // it could not be started). A shell would expand metacharacters in the
        // arguments: POSIX `$VAR` and cmd.exe `%VAR%`, the latter even inside
        // double quotes, which sent the bytecode outside this case's TempDir.
        // Arguments are native path strings (UTF-16 on Windows) so a path is
        // never narrowed through the ANSI code page on the way.
        int RunWithoutShell(const std::vector<fs::path::string_type>& argv)
        {
            if (argv.empty())
                return -1;
#ifdef _WIN32
            // _wspawnvp joins its arguments with spaces and the child re-splits
            // them by the CRT's rules, so quote each one by those rules: a run of
            // backslashes is doubled only before a quote or the closing quote.
            std::vector<std::wstring> quoted;
            quoted.reserve(argv.size());
            for (const std::wstring& arg : argv)
            {
                std::wstring q = L"\"";
                sizet backslashes = 0;
                for (const wchar_t c : arg)
                {
                    if (c == L'\\')
                    {
                        ++backslashes;
                        continue;
                    }
                    if (c == L'"')
                        q.append(backslashes * 2 + 1, L'\\');
                    else
                        q.append(backslashes, L'\\');
                    backslashes = 0;
                    q.push_back(c);
                }
                q.append(backslashes * 2, L'\\');
                q.push_back(L'"');
                quoted.push_back(std::move(q));
            }
            std::vector<const wchar_t*> wargv;
            wargv.reserve(quoted.size() + 1);
            for (const std::wstring& q : quoted)
                wargv.push_back(q.c_str());
            wargv.push_back(nullptr);
            const intptr_t rc = ::_wspawnvp(_P_WAIT, argv.front().c_str(), wargv.data());
            return static_cast<int>(rc);
#else
            std::vector<char*> cargv;
            cargv.reserve(argv.size() + 1);
            for (const std::string& arg : argv)
                cargv.push_back(const_cast<char*>(arg.c_str()));
            cargv.push_back(nullptr);
            pid_t pid = 0;
            if (::posix_spawnp(&pid, cargv[0], nullptr, nullptr, cargv.data(), environ) != 0)
                return -1;
            int status = 0;
            while (::waitpid(pid, &status, 0) < 0)
            {
                if (errno != EINTR)
                    return -1;
            }
            return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
        }

        // The interpreter's own executable (sys.executable), so RunWithoutShell
        // starts a real program: `py -3` resolves to the python.exe it picks, and
        // a `python.bat` shim first on PATH (pyenv-win) would otherwise run under
        // cmd.exe and expand %VAR% again. Empty when it cannot be resolved to an
        // absolute, existing, non-script file. The probe command carries no
        // test data, so going through the shell here expands nothing of ours.
        fs::path ResolvePythonExecutable(std::string_view python)
        {
            const std::string command = std::string{ python } +
                                        " -c \"import sys; sys.stdout.buffer.write(sys.executable.encode('utf-8'))\"";
#ifdef _WIN32
            FILE* const pipe = ::_popen(command.c_str(), "rb");
#else
            FILE* const pipe = ::popen(command.c_str(), "r");
#endif
            if (pipe == nullptr)
                return {};
            std::string utf8;
            std::array<char, 512> buffer{};
            for (sizet n; (n = std::fread(buffer.data(), 1, buffer.size(), pipe)) > 0;)
                utf8.append(buffer.data(), n);
#ifdef _WIN32
            const int rc = ::_pclose(pipe);
#else
            const int rc = ::pclose(pipe);
#endif
            if (rc != 0 || utf8.empty())
                return {};

            const fs::path executable{ std::u8string{ utf8.begin(), utf8.end() } };
            std::string extension = executable.extension().string();
            std::ranges::transform(extension, extension.begin(), [](unsigned char c)
                                   { return static_cast<char>(std::tolower(c)); });
            std::error_code ec;
            if (!executable.is_absolute() || !fs::is_regular_file(executable, ec) || extension == ".bat" ||
                extension == ".cmd")
                return {};
            return executable;
        }

        // py_compile of <script> into the file <bytecode>, named by the caller. Not
        // `-X pycache_prefix=`: that mirrors the script's absolute path under the
        // prefix, and a long worktree name under %TEMP% ran past MAX_PATH (Errno 2
        // on Windows for the two deepest scripts in C:/repos/<long name>/).
        int CompileWithoutShell(const fs::path& python, const fs::path& script, const fs::path& bytecode)
        {
            std::vector<fs::path::string_type> argv{ python.native() };
            argv.push_back(fs::path{ "-c" }.native());
            argv.push_back(fs::path{ "import py_compile, sys; py_compile.compile(sys.argv[1], cfile=sys.argv[2], doraise=True)" }.native());
            argv.push_back(script.native());
            argv.push_back(bytecode.native());
            return RunWithoutShell(argv);
        }

        void SetProcessEnv(const char* name, const char* value)
        {
#ifdef _WIN32
            (void)::_putenv_s(name, value != nullptr ? value : ""); // empty removes it on the MSVC CRT
#else
            if (value != nullptr)
                ::setenv(name, value, 1);
            else
                ::unsetenv(name);
#endif
        }
    } // namespace

    // Substitute only OS command execution: the existing compile smoke below
    // still exercises a real interpreter. Pin the launcher's Python 3 argument
    // and reject a Python 2 executable that accepts --version successfully.
    TEST(PreCommitToolingSmoke, PythonLauncherFallbackPreservesVersionSelection)
    {
        std::vector<std::string> probes;
        const auto python = FindPythonInterpreter([&probes](const char* command)
                                                  {
                                                     probes.emplace_back(command);
                                                     return probes.back().starts_with("py -3 -c ") ? 0 : 1; });
        EXPECT_EQ(python, "py -3");
        ASSERT_EQ(probes.size(), 3u);
        for (const auto& probe : probes)
        {
            EXPECT_NE(probe.find("sys.version_info[0] != 3"), std::string::npos);
        }
    }

    TEST(PreCommitToolingSmoke, NoPython3InterpreterReturnsEmpty)
    {
        EXPECT_TRUE(FindPythonInterpreter([](const char*)
                                          { return 1; })
                        .empty());
    }

    TEST(PreCommitToolingSmoke, EveryToolingPythonScriptCompiles)
    {
        const std::string python = FindPythonInterpreter(std::system);
        if (python.empty())
        {
            GTEST_SKIP() << "No usable Python interpreter on PATH "
                            "(tried python, python3, py -3) — skipping syntactic check.";
        }
        const fs::path executable = ResolvePythonExecutable(python);
        ASSERT_FALSE(executable.empty()) << "'" << python << "' runs but sys.executable is not an absolute, "
                                         << "existing program (a .bat/.cmd shim cannot run without cmd.exe)";

        const fs::path scriptsDir = RepoRoot() / "OloEngine" / "tests" / "scripts";
        ASSERT_TRUE(fs::exists(scriptsDir));

        std::vector<fs::path> scripts;
        std::error_code ec;
        for (auto& entry : fs::directory_iterator(scriptsDir, ec))
        {
            if (ec)
                break;
            if (entry.is_regular_file() && entry.path().extension() == ".py")
                scripts.push_back(entry.path());
        }
        ASSERT_FALSE(scripts.empty()) << "No .py files in " << scriptsDir.string();
        std::ranges::sort(scripts);

        struct Failure
        {
            std::string Path;
            int ExitCode;
        };
        std::vector<Failure> failures;

        // The bytecode goes under this case's own temp dir, not the shared
        // scripts/__pycache__: three test processes compiling the same script
        // at once replaced the same .pyc and one py_compile failed in each
        // (#2102's concurrent prefix runs).
        // One short file per script, whatever the script's own path.
        const fs::path bytecode = TempDir("pycache");
        sizet number = 0;
        for (const auto& path : scripts)
        {
            // py_compile parses to bytecode without execution. Returns
            // 0 on success, non-zero on syntax error.
            const int rc = CompileWithoutShell(executable, path, bytecode / (std::to_string(number++) + ".pyc"));
            if (rc != 0)
                failures.push_back({ path.generic_string(), rc });
        }

        if (!failures.empty())
        {
            std::ostringstream oss;
            oss << failures.size() << " Python script(s) failed py_compile:\n";
            for (const auto& f : failures)
            {
                oss << "----\n"
                    << f.Path << "\n"
                    << "    py_compile exit code: " << f.ExitCode << "\n"
                    << "    re-run manually: " << executable.string()
                    << " -m py_compile " << f.Path << "\n";
            }
            FAIL() << oss.str();
        }
    }

    // The compile hands its paths to Python without a shell. A shell expands a
    // set variable's name in cmd.exe (`%VAR%`, even inside double quotes) and
    // POSIX (`$VAR`) syntax, which once sent the bytecode outside TempDir().
    // Python creates the directory its argv[1] names, so the literal name must
    // appear and no expanded sibling. (The compile itself is
    // EveryToolingPythonScriptCompiles above, on the same RunWithoutShell.)
    TEST(PreCommitToolingSmoke, PythonArgumentsAreNotShellExpanded)
    {
        const std::string python = FindPythonInterpreter(std::system);
        if (python.empty())
        {
            GTEST_SKIP() << "No usable Python interpreter on PATH (tried python, python3, py -3).";
        }
        const fs::path executable = ResolvePythonExecutable(python);
        ASSERT_FALSE(executable.empty()) << "'" << python << "' runs but sys.executable is not an absolute, "
                                         << "existing program (a .bat/.cmd shim cannot run without cmd.exe)";

        // The case owns this variable: set by nobody else, removed afterwards.
        constexpr const char* kProbeVariable = "OLO_PYARG_PROBE";
        if (std::getenv(kProbeVariable) != nullptr)
        {
            GTEST_SKIP() << kProbeVariable << " is already set; this case needs it to itself.";
        }
        SetProcessEnv(kProbeVariable, "expanded");

        const fs::path root = TempDir();
        const fs::path literal = root / "pct%OLO_PYARG_PROBE%-dollar$OLO_PYARG_PROBE";
        std::vector<fs::path::string_type> argv{ executable.native() };
        argv.push_back(fs::path{ "-c" }.native());
        argv.push_back(fs::path{ "import pathlib, sys; pathlib.Path(sys.argv[1]).mkdir()" }.native());
        argv.push_back(literal.native());
        const int rc = RunWithoutShell(argv);
        SetProcessEnv(kProbeVariable, nullptr);
        ASSERT_EQ(rc, 0) << "python -c mkdir of " << literal.string() << " failed";

        std::error_code ec;
        EXPECT_TRUE(fs::is_directory(literal, ec)) << "the literal directory was not created: " << literal.string();

        std::vector<std::string> strays;
        for (auto it = fs::directory_iterator(root, ec); !ec && it != fs::directory_iterator{}; it.increment(ec))
        {
            if (it->path() != literal)
                strays.push_back(it->path().filename().string());
        }
        EXPECT_FALSE(ec) << "listing " << root.string() << ": " << ec.message();
        EXPECT_TRUE(strays.empty()) << "a shell-expanded name was created instead: "
                                    << (strays.empty() ? std::string{} : strays.front());
    }
} // namespace OloEngine::Tests
