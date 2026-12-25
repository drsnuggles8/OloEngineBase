#pragma once

// Windows only: the crash dump of CrashDialogGuard.cpp, for a crash another handler
// reports. The guard itself needs no call; it installs before the static initialisers.

namespace OloEngine::Tests::CrashDialogGuard
{
    /// Write the process's one minidump from a second process. `exceptionPointers` is
    /// the crash's EXCEPTION_POINTERS and `crashedThreadId` the thread it happened on.
    /// Later calls wait for the first and return its result. A MiniDumpWriterFn.
    bool WriteDump(void* exceptionPointers, unsigned long crashedThreadId);
} // namespace OloEngine::Tests::CrashDialogGuard
