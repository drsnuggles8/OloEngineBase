#pragma once

// --olo-crash-dump-dir=<dir>: the engine's CrashReporter armed for a whole test
// run (#2102).
//
// gtest catches an access violation in a test body on the main thread and
// reports it as a failure. A crash anywhere else -- a worker or driver thread,
// a static destructor, a teardown gtest does not wrap -- ends the process with
// no stack and no test name: the monolithic Debug run of #2102 died that way at
// a different test each time. Armed, the reporter writes a minidump and a text
// report (the log ring buffer included) to <dir>, and the report's application
// name is the test that was running.

namespace OloEngine::Tests::CrashDumps
{
    // Arm the reporter for the run when the option names a directory, and keep
    // the running test's name in its reports. Call after InitGoogleTest.
    void ArmFromOptions();

    // CrashReporterTest drives the same process-wide reporter into its own temp
    // directory and shuts it down after each case. It suspends the run's
    // reporter for the case and resumes it after, so neither loses the other:
    // the run's GPU line and the running test's name come back with it.
    void SuspendForTest();
    void ResumeAfterTest();
} // namespace OloEngine::Tests::CrashDumps
