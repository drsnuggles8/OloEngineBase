// OLO_TEST_LAYER: unit
//
// How oloctl reads the discovery files a running editor writes: which files in the
// temp directory it considers, what it takes from one, and which hosts count as this
// machine (the check that decides whether a token may be sent).

#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "OloCtl/EditorDiscovery.h"
#include "TestTempDir.h"

#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

TEST(OloCtlEditorDiscovery, TheScanSkipsOtherProgramsFilesWhateverTheirNames)
{
    const fs::path directory = OloEngine::Tests::TempDir();
    std::ofstream(directory / "oloengine-mcp-7346.json") << "{}";
    std::ofstream(directory / "oloengine-mcp-7345.json") << "{}";
    std::ofstream(directory / "oloengine-mcp-7345.json.tmp") << "{}"; // being written
    std::ofstream(directory / "oloengine-mcp.json") << "{}";
    // No single code page holds both scripts, so on Windows path::string() throws
    // for this name, and one such file in %TEMP% used to end the program.
    std::ofstream(directory / fs::path(u8"\u65E5\u672C-\u0434\u0430.json")) << "{}";

    const auto found = OloCtl::FindDiscoveryFiles(directory);
    ASSERT_EQ(found.size(), 2u);
    EXPECT_EQ(found[0].filename(), "oloengine-mcp-7345.json");
    EXPECT_EQ(found[1].filename(), "oloengine-mcp-7346.json");
    EXPECT_TRUE(OloCtl::FindDiscoveryFiles(directory / "missing").empty());
}

TEST(OloCtlEditorDiscovery, AFileIsReadWholeOrNotAtAll)
{
    const fs::path file = OloEngine::Tests::TempFile("oloengine-mcp-7345.json");
    std::string error;
    EXPECT_FALSE(OloCtl::ReadDiscoveryFile(file, error).has_value());
    EXPECT_NE(error.find("cannot read"), std::string::npos) << error;

    std::ofstream(file) << R"({"url":"http://127.0.0.1:7345/mcp","tok)";
    EXPECT_FALSE(OloCtl::ReadDiscoveryFile(file, error).has_value());

    // As an editor older than issue #2160 writes it.
    std::ofstream(file) << R"({"host":"127.0.0.1","port":7345,"token":"abc","url":"http://127.0.0.1:7345/mcp"})";
    const auto older = OloCtl::ReadDiscoveryFile(file, error);
    ASSERT_TRUE(older.has_value()) << error;
    EXPECT_EQ(older->Token, "abc");
    EXPECT_EQ(older->Port, 7345);
    EXPECT_EQ(older->ProcessId, 0);
    EXPECT_TRUE(older->WorkingDirectory.empty());

    std::ofstream(file) << R"({"token":"abc","url":"http://127.0.0.1:7345/mcp","processId":42,"workingDirectory":"C:/repos/X/OloEditor"})";
    const auto current = OloCtl::ReadDiscoveryFile(file, error);
    ASSERT_TRUE(current.has_value()) << error;
    EXPECT_EQ(current->ProcessId, 42);
    EXPECT_EQ(current->WorkingDirectory, fs::path("C:/repos/X/OloEditor"));
}

TEST(OloCtlEditorDiscovery, OnlyAProvablyLocalHostIsThisMachine)
{
    for (const char* url : { "http://127.0.0.1:7345/mcp", "http://localhost/mcp", "http://[::1]:7345/mcp", "http://127.8.9.10/" })
        EXPECT_TRUE(OloCtl::IsLoopbackHost(OloCtl::UrlHost(url))) << url;
    for (const char* url : { "http://127.evil.com/mcp", "http://127.0.0.1.evil.com/", "http://10.0.0.1:7345/mcp", "http://[::2]/", "127.0.0.1:7345", "" })
        EXPECT_FALSE(OloCtl::IsLoopbackHost(OloCtl::UrlHost(url))) << url;
}
