#pragma once

#include <exception>
#include <filesystem>
#include <string>

namespace OloEngine
{
    class CrashReporter
    {
      public:
        /// Install crash handlers and set the directory for crash report output.
        /// Log is auto-initialized via Meyer's singleton, so ringbuffer sink is always available.
        static void Init(const std::filesystem::path& crashReportDir = "CrashReports");

        /// Uninstall crash handlers. Call during shutdown.
        static void Shutdown();

        /// Set identifiers shown in crash reports (e.g. from game.manifest).
        static void SetApplicationInfo(const std::string& name, const std::string& version);

        /// Cache whether the application runs in headless mode (no message boxes on crash).
        static void SetHeadless(bool headless);

        /// Store the GPU renderer string for inclusion in crash reports.
        static void SetGPUInfo(const std::string& info);

        /// The GPU renderer string reports carry, so a caller that borrows the
        /// reporter (a test that writes its own) can hand the real one back.
        [[nodiscard]] static std::string GetGPUInfo();

        /// Store the active test identifier for inclusion in crash reports,
        /// separate from application metadata so Application construction
        /// cannot overwrite it.
        static void SetTestContext(const std::string& testName);

        /// The active test identifier reports carry (empty outside a test run).
        [[nodiscard]] static std::string GetTestContext();

        /// Manually generate a crash report for a caught C++ exception.
        /// The process continues after this call.
        static void ReportCaughtException(const std::exception& e);

        /// Manually generate a crash report for an unknown fatal error.
        /// The process continues after this call.
        static void ReportFatalError(const std::string& message);

        /// Write crash report (also used by platform-specific handlers).
        static void WriteCrashReport(const std::string& exceptionType,
                                     const std::string& exceptionDetail,
                                     void* exceptionPointersOrNull);

      private:
        static void InstallPlatformHandlers();
        static void UninstallPlatformHandlers();
        static std::string CollectSystemInfo();
        static std::string GetTimestamp();
    };
} // namespace OloEngine
