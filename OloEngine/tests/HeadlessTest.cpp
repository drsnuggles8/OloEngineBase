#include "OloEnginePCH.h"
#include <gtest/gtest.h>
#include "TestTempDir.h"

#include "OloEngine/Core/Application.h"
#include "OloEngine/Server/ServerConfig.h"
#include "OloEngine/Server/ServerConfigSerializer.h"
#include "OloEngine/Server/ServerConsole.h"
#include "OloEngine/Server/ServerMonitor.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace OloEngine;

// A temp filename unique to this process and this gtest case. The timestamp keeps
// successive calls WITHIN one case apart; cross-process isolation is the helper's.
static std::filesystem::path UniqueTempPath(const char* baseName)
{
    auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    std::ostringstream oss;
    oss << baseName << "_" << now << ".yaml";
    return OloEngine::Tests::TempFile(oss.str());
}

// RAII guard that removes a file on destruction
struct TempFileGuard
{
    std::filesystem::path Path;

    explicit TempFileGuard(std::filesystem::path p) : Path(std::move(p)) {}

    ~TempFileGuard()
    {
        std::error_code ec;
        std::filesystem::remove(Path, ec);
    }

    TempFileGuard(const TempFileGuard&) = delete;
    TempFileGuard& operator=(const TempFileGuard&) = delete;
};

// ============================================================================
// ApplicationSpecification headless flag
// ============================================================================

TEST(HeadlessMode, ApplicationSpecDefaultsToNonHeadless)
{
    ApplicationSpecification spec;
    EXPECT_FALSE(spec.IsHeadless);
}

TEST(HeadlessMode, ApplicationSpecHeadlessFlag)
{
    ApplicationSpecification spec;
    spec.IsHeadless = true;
    EXPECT_TRUE(spec.IsHeadless);
}

// ============================================================================
// ServerConfig defaults
// ============================================================================

TEST(ServerConfig, DefaultValues)
{
    ServerConfig config;
    EXPECT_EQ(config.Port, 7777);
    // Loopback unless configured (issue #2007): a server for remote players opts in.
    EXPECT_EQ(config.Bind, ENetworkBindScope::Loopback);
    EXPECT_EQ(config.MaxPlayers, 64u);
    EXPECT_EQ(config.TickRate, 60u);
    // Replication rate is deliberately independent of the simulation tick rate:
    // 60 Hz of physics does not mean 60 Hz of wire traffic.
    EXPECT_EQ(config.SnapshotRate, 20u);
    EXPECT_TRUE(config.ScenePath.empty());
    EXPECT_TRUE(config.Password.empty());
    EXPECT_EQ(config.LogLevel, "Info");
    EXPECT_EQ(config.AutoSaveInterval, 300u);
}

// ============================================================================
// ServerConfigSerializer - command line parsing
// ============================================================================

TEST(ServerConfigSerializer, ParseEmptyCommandLine)
{
    char* argv[] = { const_cast<char*>("server") };
    ServerConfig config = ServerConfigSerializer::ParseCommandLine(1, argv);
    EXPECT_EQ(config.Port, 7777); // defaults
}

TEST(ServerConfigSerializer, ParsePortFlag)
{
    char* argv[] = { const_cast<char*>("server"), const_cast<char*>("--port"), const_cast<char*>("9999") };
    ServerConfig config = ServerConfigSerializer::ParseCommandLine(3, argv);
    EXPECT_EQ(config.Port, 9999);
}

TEST(ServerConfigSerializer, ParseBindFlag)
{
    char* any[] = { const_cast<char*>("server"), const_cast<char*>("--bind"), const_cast<char*>("any") };
    EXPECT_EQ(ServerConfigSerializer::ParseCommandLine(3, any).Bind, ENetworkBindScope::AllInterfaces);

    char* loopback[] = { const_cast<char*>("server"), const_cast<char*>("--bind"), const_cast<char*>("loopback") };
    EXPECT_EQ(ServerConfigSerializer::ParseCommandLine(3, loopback).Bind, ENetworkBindScope::Loopback);

    // An unknown value is an error and keeps the loopback default, never all interfaces.
    char* bad[] = { const_cast<char*>("server"), const_cast<char*>("--bind"), const_cast<char*>("0.0.0.0") };
    EXPECT_EQ(ServerConfigSerializer::ParseCommandLine(3, bad).Bind, ENetworkBindScope::Loopback);
}

TEST(ServerConfigSerializer, ParseMultipleFlags)
{
    char* argv[] = {
        const_cast<char*>("server"),
        const_cast<char*>("--port"),
        const_cast<char*>("8888"),
        const_cast<char*>("--max-players"),
        const_cast<char*>("32"),
        const_cast<char*>("--tick-rate"),
        const_cast<char*>("30"),
        const_cast<char*>("--scene"),
        const_cast<char*>("Scenes/Test.oloscene"),
    };
    ServerConfig config = ServerConfigSerializer::ParseCommandLine(9, argv);
    EXPECT_EQ(config.Port, 8888);
    EXPECT_EQ(config.MaxPlayers, 32u);
    EXPECT_EQ(config.TickRate, 30u);
    EXPECT_EQ(config.ScenePath, "Scenes/Test.oloscene");
}

// ============================================================================
// ServerConfigSerializer - YAML load/save round-trip
// ============================================================================

TEST(ServerConfigSerializer, YAMLRoundTrip)
{
    auto testPath = UniqueTempPath("olotest_roundtrip");
    TempFileGuard guard(testPath);
    const std::string testFile = testPath.string();

    // Create config
    ServerConfig original;
    original.Port = 1234;
    original.Bind = ENetworkBindScope::AllInterfaces;
    original.MaxPlayers = 16;
    original.TickRate = 30;
    original.ScenePath = "Scenes/World.oloscene";
    original.Password = "testpass";
    original.LogLevel = "Debug";
    original.AutoSaveInterval = 600;

    // Save
    ASSERT_TRUE(ServerConfigSerializer::SaveToFile(original, testFile));
    ASSERT_TRUE(std::filesystem::exists(testFile));

    // Load
    ServerConfig loaded = ServerConfigSerializer::LoadFromFile(testFile);

    EXPECT_EQ(loaded.Port, original.Port);
    EXPECT_EQ(loaded.Bind, ENetworkBindScope::AllInterfaces);
    EXPECT_EQ(loaded.MaxPlayers, original.MaxPlayers);
    EXPECT_EQ(loaded.TickRate, original.TickRate);
    EXPECT_EQ(loaded.ScenePath, original.ScenePath);
    EXPECT_EQ(loaded.Password, original.Password);
    EXPECT_EQ(loaded.LogLevel, original.LogLevel);
    EXPECT_EQ(loaded.AutoSaveInterval, original.AutoSaveInterval);
}

TEST(ServerConfigSerializer, LoadMissingFileReturnsDefaults)
{
    auto missingPath = UniqueTempPath("olotest_nonexistent");
    ServerConfig config = ServerConfigSerializer::LoadFromFile(missingPath.string());
    EXPECT_EQ(config.Port, 7777);
    EXPECT_EQ(config.MaxPlayers, 64u);
}

TEST(ServerConfigSerializer, CommandLineOverridesConfigFile)
{
    auto testPath = UniqueTempPath("olotest_override");
    TempFileGuard guard(testPath);
    const std::string testFile = testPath.string();

    // Save a config file with port 1234
    ServerConfig fileConfig;
    fileConfig.Port = 1234;
    fileConfig.MaxPlayers = 8;
    ASSERT_TRUE(ServerConfigSerializer::SaveToFile(fileConfig, testFile));

    // Command line overrides port to 9999
    std::string configArg = testFile;
    char* argv[] = {
        const_cast<char*>("server"),
        const_cast<char*>("--config"),
        const_cast<char*>(configArg.c_str()),
        const_cast<char*>("--port"),
        const_cast<char*>("9999"),
    };
    ServerConfig config = ServerConfigSerializer::ParseCommandLine(5, argv);

    EXPECT_EQ(config.Port, 9999);     // overridden
    EXPECT_EQ(config.MaxPlayers, 8u); // from file
}

// ============================================================================
// ServerConsole - basic functionality
// ============================================================================

TEST(ServerConsole, ImplementsIConsoleInterface)
{
    ServerConsole console;
    IConsole* iface = &console;

    // Verify the IConsole interface is satisfied
    EXPECT_NE(iface, nullptr);
}

TEST(ServerConsole, RegisterAndHasCommands)
{
    ServerConsole console;
    console.Initialize();

    // After initialization, built-in commands should be registered
    // We can't easily test ProcessInput without stdin, but we verify it doesn't crash
    console.Shutdown();
}

TEST(ServerConsole, RegisterCustomCommand)
{
    ServerConsole console;

    bool called = false;
    console.RegisterCommand("test", [&called](const std::vector<std::string>&)
                            { called = true; });

    // Inject input and process to trigger the handler (no stdin thread needed)
    console.InjectInput("test");
    console.ProcessInput();
    EXPECT_TRUE(called);
}

// `help` lists every registered command, the app's own included. It used to
// print a fixed list of the four built-ins, so OloServer's players, kick, say,
// save, reload and stats were undiscoverable from the console.
TEST(ServerConsole, HelpListsEveryRegisteredCommandSortedWithItsDescription)
{
    ServerConsole console;
    console.Initialize();
    console.RegisterCommand("digest", [](const std::vector<std::string>&) {}, "Print the state digest");
    console.RegisterCommand("undocumented", [](const std::vector<std::string>&) {});

    const std::vector<std::string> lines = console.GetHelpLines();
    console.Shutdown();

    const auto lineFor = [&lines](std::string_view name) -> std::string
    {
        for (const std::string& line : lines)
            if (line.find(std::string("  ") + std::string(name) + " ") == 0)
                return line;
        return {};
    };
    EXPECT_NE(lineFor("digest").find("Print the state digest"), std::string::npos);
    EXPECT_NE(lineFor("undocumented").find("(no description)"), std::string::npos);
    for (const char* builtIn : { "help", "quit", "status", "stop" })
        EXPECT_FALSE(lineFor(builtIn).empty()) << builtIn;
    EXPECT_TRUE(std::ranges::is_sorted(lines));
}

TEST(ServerConsole, MessageSendCallback)
{
    ServerConsole console;

    std::string lastMessage;
    console.SetMessageSendCallback([&lastMessage](const std::string& msg)
                                   { lastMessage = msg; });

    // Inject input — the callback receives the raw line before command dispatch
    console.InjectInput("hello world");
    console.ProcessInput();
    EXPECT_EQ(lastMessage, "hello world");
}

// ============================================================================
// ApplicationSpecification - configurable tick rate
// ============================================================================

TEST(HeadlessMode, DefaultTickRate)
{
    ApplicationSpecification spec;
    EXPECT_EQ(spec.HeadlessTickRate, 60u);
}

TEST(HeadlessMode, CustomTickRate)
{
    ApplicationSpecification spec;
    spec.HeadlessTickRate = 30;
    EXPECT_EQ(spec.HeadlessTickRate, 30u);
}

TEST(HeadlessMode, TickRateFromServerConfig)
{
    char* argv[] = {
        const_cast<char*>("server"),
        const_cast<char*>("--tick-rate"),
        const_cast<char*>("128"),
    };
    ServerConfig config = ServerConfigSerializer::ParseCommandLine(3, argv);
    EXPECT_EQ(config.TickRate, 128u);

    // Verify it would map to ApplicationSpecification
    ApplicationSpecification spec;
    spec.HeadlessTickRate = config.TickRate;
    EXPECT_EQ(spec.HeadlessTickRate, 128u);
}

// ============================================================================
// ServerMonitor - basic functionality
// ============================================================================

// ServerMonitor tests retired -- all three were "does not crash on
// construction / setter / RecordTick" smoke. The class has no
// observable state surface to assert against post-call (ForceReport
// writes to a logger and returns void). When the class grows public
// queries (current measured Hz, latest budget breach), pin those.
// See docs/testing.md section 4.5 (lifecycle smoke).

// A console argument with spaces (a trace path) is one argument when quoted.
TEST(ServerConsoleTokenize, AQuotedRunIsOneArgumentAndPlainWordsSplitOnSpaces)
{
    using OloEngine::ServerConsole;
    EXPECT_EQ(ServerConsole::TokenizeCommandLine(R"(trace save "C:/Trace Output/run.json")"),
              (std::vector<std::string>{ "trace", "save", "C:/Trace Output/run.json" }));
    EXPECT_EQ(ServerConsole::TokenizeCommandLine("  submit   Kestrel.AdvanceTo  0011 "), (std::vector<std::string>{ "submit", "Kestrel.AdvanceTo", "0011" }));
    EXPECT_EQ(ServerConsole::TokenizeCommandLine(R"(say "")"), (std::vector<std::string>{ "say", "" }));
    EXPECT_TRUE(ServerConsole::TokenizeCommandLine("   ").empty());
}
