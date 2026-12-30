#pragma once
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/CVar.h"
#include "OloEngine/Core/DiscreteGpuPreference.h"
#include "OloEngine/Core/LaunchTimeline.h"
#include "OloEngine/Core/ProcessConsole.h"
#include "OloEngine/Debug/CrashReporter.h"
#include "OloEngine/Debug/Instrumentor.h"

#if defined(OLO_PLATFORM_WINDOWS) || defined(OLO_PLATFORM_LINUX)

extern OloEngine::Application* OloEngine::CreateApplication(ApplicationCommandLineArgs args);

int main(int argc, char** argv)
{
    const auto entry = OloEngine::LaunchTimeline::Clock::now();
    const auto wall = std::chrono::system_clock::now();
    // `--console` (issue #2007): OloEditor is a Windows-subsystem program with no
    // console window. Attach one BEFORE the log exists: spdlog's console sink reads
    // the stdout handle once, when Log::Initialize constructs it.
    const OloEngine::ProcessConsole::EState consoleState = OloEngine::ProcessConsole::AttachIfRequested(argc, argv);

    // A program whose earlier logs matter defines how many to keep before it includes this.
#ifdef OLO_KEPT_LOGS
    OloEngine::Log::KeepPreviousLogs(OLO_KEPT_LOGS);
#endif
    // Log is initialized automatically on first use (Meyer's singleton).
    // Force initialization here so log file + crash ring buffer are ready early.
    OloEngine::Log::Initialize();
    if (OloEngine::ApplicationCommandLineArgs{ argc, argv }.Contains("--launch-timeline"))
        OloEngine::LaunchTimeline::Begin(entry, wall);
    OloEngine::CrashReporter::Init();
    OloEngine::ProcessConsole::LogState(consoleState);

    // `--set NAME=VALUE`, before CreateApplication and therefore before any
    // subsystem can cache a value. Applying it later would reinvent the exact
    // bug the change notification exists to fix: the value would be right in
    // the registry and wrong in whoever read it at init.
    //
    // Shared by OloEditor, OloRuntime and OloServer — this main() is the one
    // they all use, so there is no per-app copy to keep in sync. Unknown names
    // and malformed arguments are logged and the launch continues; a typo in a
    // debug switch is not a reason to refuse to start, but it must not be
    // silent either.
    {
        const OloEngine::CVars::CommandLineResult cvarArgs = OloEngine::CVars::ApplyCommandLine(argc, argv);
        for (const std::string& error : cvarArgs.Errors)
        {
            OLO_CORE_WARN("[CVar] {}", error);
        }
        if (cvarArgs.Applied > 0)
        {
            OLO_CORE_INFO("[CVar] applied {} --set argument(s) before startup", cvarArgs.Applied);
        }
    }

    int exitCode = EXIT_SUCCESS;
    OloEngine::Application* app = nullptr;
    bool profileSessionActive = false;

    try
    {
        OLO_PROFILE_BEGIN_SESSION("Startup", "OloProfile-Startup.json");
        profileSessionActive = true;
        app = OloEngine::CreateApplication({ argc, argv });
        OLO_PROFILE_END_SESSION();
        profileSessionActive = false;
        // The application refused to start and has said why (OloRuntime in a folder it
        // cannot write to).
        if (!app)
        {
            OloEngine::CrashReporter::Shutdown();
            return EXIT_FAILURE;
        }

        OLO_PROFILE_BEGIN_SESSION("Runtime", "OloProfile-Runtime.json");
        profileSessionActive = true;
#ifdef OLO_HEADLESS
        app->RunHeadless();
#else
        if (app->IsHeadless())
        {
            app->RunHeadless();
        }
        else
        {
            app->Run();
        }
#endif
        // Launch-smoke-test mode (`--smoke-test`): the run loop auto-closes once
        // it has completed the configured ticks. If the app instead shut down
        // before that (e.g. a layer aborted startup), the launch did not fully
        // succeed — report it as a failure so CI / the in-suite test catch it.
        if (app->IsSmokeTest() && !app->SmokeTestPassed())
        {
            OLO_CORE_ERROR("[SmokeTest] FAILED — application shut down before completing startup validation.");
            exitCode = EXIT_FAILURE;
        }
        // The app closed itself because it could not do what it was started to
        // do (Application::CloseWithFailure); its reason is already in the log.
        if (app->GetExitCode() != EXIT_SUCCESS)
        {
            exitCode = app->GetExitCode();
        }

        OLO_PROFILE_END_SESSION();
        profileSessionActive = false;
    }
    catch (const std::exception& e)
    {
        if (profileSessionActive)
        {
            OLO_PROFILE_END_SESSION();
            profileSessionActive = false;
        }
        OloEngine::CrashReporter::ReportCaughtException(e);
        exitCode = EXIT_FAILURE;
    }
    catch (...)
    {
        if (profileSessionActive)
        {
            OLO_PROFILE_END_SESSION();
            profileSessionActive = false;
        }
        OloEngine::CrashReporter::ReportFatalError("Unknown exception caught in main loop");
        exitCode = EXIT_FAILURE;
    }

    OLO_PROFILE_BEGIN_SESSION("Shutdown", "OloProfile-Shutdown.json");
    delete app;
    OLO_PROFILE_END_SESSION();

    OloEngine::CrashReporter::Shutdown();

    return exitCode;
}

#endif
