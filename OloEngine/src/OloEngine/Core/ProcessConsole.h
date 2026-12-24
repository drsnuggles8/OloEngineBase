#pragma once

// The process console behind the `--console` flag (issue #2007).
//
// OloEditor links as a Windows-subsystem program, so Windows gives it no console
// window: every log line already reaches OloEditor/OloEngine.log and the editor's
// Console panel. `--console` asks for one back, for watching the log live from a
// terminal. It must run before Log::Initialize, because spdlog's console sink reads
// the stdout handle once, when it is constructed.
//
// OloRuntime is one too in Release and Dist, where it is the shipped game (#2163).
// OloServer and a Debug OloRuntime are console programs: they already have a console
// and `--console` changes nothing there.

namespace OloEngine::ProcessConsole
{
    enum class EState
    {
        NoConsole,        // no console window; the log goes to the log file (and the editor's Console panel)
        Inherited,        // the process started with a console (a console-subsystem program)
        AttachedToParent, // --console: attached to the console of the launching terminal
        Allocated,        // --console: no parent console, so a new console window was opened
        AttachFailed,     // --console was passed but no console could be attached or opened
        NotApplicable     // not Windows: the terminal is the console
    };

    // Reads argv for `--console`; when present and the process has no console,
    // attaches to the parent's console or opens a new one and points stdout,
    // stderr and stdin at it (a stream the parent redirected to a file or pipe is
    // left alone). Call first thing in main().
    [[nodiscard]] EState AttachIfRequested(int argc, char** argv);

    // One log line saying which console the process has and how to get one.
    void LogState(EState state);
} // namespace OloEngine::ProcessConsole
