// OLO_TEST_LAYER: unit
// =============================================================================
// TestTempDirTest -- contracts of the suite's own scratch-path helper.
//
// Everything that writes a file during a test now routes through TestTempDir.h,
// so a regression here is a regression in test isolation across the whole suite
// (issue #789). The properties worth pinning are the ones a plain
// `temp_directory_path() / "name"` silently lacks.
// =============================================================================

#include "OloEnginePCH.h"
#include <gtest/gtest.h>
#include <gtest/gtest-spi.h> // EXPECT_NONFATAL_FAILURE
#include "TestOptions.h"
#include "TestStagedFiles.h"
#include "TestTempDir.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace
{
    [[nodiscard]] std::string CurrentPidString()
    {
#if defined(_WIN32)
        return std::to_string(static_cast<unsigned long>(::_getpid()));
#else
        return std::to_string(static_cast<unsigned long>(::getpid()));
#endif
    }
} // namespace

TEST(TestTempDir, RootIsAnExistingProcessOwnedDirectory)
{
    const std::filesystem::path& root = OloEngine::Tests::TempRoot();

    ASSERT_TRUE(std::filesystem::exists(root)) << root.string();
    EXPECT_TRUE(std::filesystem::is_directory(root));

    const std::string leaf = root.filename().string();

    // A flat `OloEngineTests-` prefix, NOT a shared `OloEngineTests/` parent: a
    // fixed-name directory in a sticky, world-writable /tmp cannot be created by
    // any account except the one that made it, and this repo's CI runs as its own
    // user alongside others. The prefix keeps a manual sweep just as easy.
    EXPECT_TRUE(leaf.starts_with("OloEngineTests-")) << leaf;
    EXPECT_NE("OloEngineTests", root.parent_path().filename().string())
        << "a shared fixed-name parent reintroduces the cross-user /tmp hazard";

    // Named after THIS process so a post-mortem can attribute leftovers...
    EXPECT_NE(std::string::npos, leaf.find("-" + CurrentPidString() + "_")) << leaf;

    // ...but PID alone is not enough: a recycled PID would collide with a crashed
    // run's leftover directory. The random tag is what makes the claim exclusive.
    EXPECT_GT(leaf.size(), std::string("OloEngineTests-").size() + CurrentPidString().size() + 1)
        << "the root leaf carries only a pid; PID reuse would let it adopt a stale tree";
}

TEST(TestTempDir, CaseDirectoryIsUnderTheRootAndNamedAfterTheCase)
{
    const std::filesystem::path dir = OloEngine::Tests::TempDir();

    ASSERT_TRUE(std::filesystem::is_directory(dir)) << dir.string();
    EXPECT_EQ(OloEngine::Tests::TempRoot(), dir.parent_path());
    EXPECT_NE(std::string::npos, dir.filename().string().find("CaseDirectoryIsUnderTheRoot"));
}

TEST(TestTempDir, LabelsGiveTheSameCaseSeveralIndependentDirectories)
{
    const std::filesystem::path plain = OloEngine::Tests::TempDir();
    const std::filesystem::path a = OloEngine::Tests::TempDir("alpha");
    const std::filesystem::path b = OloEngine::Tests::TempDir("beta");

    EXPECT_NE(plain, a);
    EXPECT_NE(a, b);
    EXPECT_TRUE(std::filesystem::is_directory(a));
    EXPECT_TRUE(std::filesystem::is_directory(b));

    // Same case + same label is stable, so a helper can re-derive the path
    // instead of threading it through.
    EXPECT_EQ(a, OloEngine::Tests::TempDir("alpha"));
}

// The clean slate is per TEST, not per call. Helpers like
// MeshCookingFactoryCacheTest's MakeUniqueScratchDir() call TempDir() repeatedly
// and rely on earlier content surviving; a wipe-every-call implementation would
// destroy it, and would do so silently.
TEST(TestTempDir, RepeatedCallsWithinOneTestKeepEarlierContent)
{
    const std::filesystem::path dir = OloEngine::Tests::TempDir("scratch");
    {
        std::ofstream out(dir / "first.txt");
        ASSERT_TRUE(out.is_open());
        out << "kept";
    }

    ASSERT_EQ(dir, OloEngine::Tests::TempDir("scratch"));
    EXPECT_TRUE(std::filesystem::exists(dir / "first.txt"))
        << "a second TempDir() call for the same label wiped the first call's content";

    // ...and a DIFFERENT label in the same test must not disturb it either.
    (void)OloEngine::Tests::TempDir("other");
    EXPECT_TRUE(std::filesystem::exists(dir / "first.txt"));
}

// The check sits in TearDownTestSuite because it must run after the test has ended.
class TestTempDirRemoval : public ::testing::Test
{
  protected:
    static void TearDownTestSuite()
    {
        if (s_Removed.empty()) // the case was filtered out
        {
            return;
        }
        EXPECT_EQ(OloEngine::Tests::Options().KeepTemp, std::filesystem::exists(s_Removed)) << s_Removed.string();
        EXPECT_TRUE(std::filesystem::exists(s_Kept)) << "a directory nobody asked to remove is gone: " << s_Kept.string();
    }

    static inline std::filesystem::path s_Removed;
    static inline std::filesystem::path s_Kept;
};

TEST_F(TestTempDirRemoval, ADirectoryMarkedForRemovalIsGoneWhenItsTestHasEnded)
{
    s_Removed = OloEngine::Tests::TempDir("removed");
    s_Kept = OloEngine::Tests::TempDir("kept");
    std::filesystem::create_directories(s_Removed / "sub");
    std::ofstream(s_Removed / "sub" / "file.txt") << "x";
    OloEngine::Tests::RemoveAtTestEnd(s_Removed);
    EXPECT_TRUE(std::filesystem::exists(s_Removed / "sub" / "file.txt")) << "it must stay until the test has ended";

    EXPECT_NONFATAL_FAILURE(OloEngine::Tests::RemoveAtTestEnd(OloEngine::Tests::TempRoot()), "RemoveAtTestEnd()");
    EXPECT_NONFATAL_FAILURE(OloEngine::Tests::RemoveAtTestEnd(OloEngine::Tests::TempRoot() / "."), "RemoveAtTestEnd()");
    EXPECT_NONFATAL_FAILURE(OloEngine::Tests::RemoveAtTestEnd(OloEngine::Tests::TempRoot() / ".."), "RemoveAtTestEnd()");
}

// Under `--gtest_repeat` this case runs several times in ONE process and resolves
// to the same directory each time, so a leftover from the previous iteration
// would make the EXPECT_FALSE below fail. That is the regression this asserts:
// the fixtures migrated in #789 dropped their `SetUp` remove_all on the promise
// that TempDir() hands back an EMPTY directory at the start of every test.
TEST(TestTempDir, TempFileHasAnExistingParentButDoesNotExistItself)
{
    const std::filesystem::path file = OloEngine::Tests::TempFile("config.yaml");

    EXPECT_TRUE(std::filesystem::is_directory(file.parent_path()));
    // A test that wants a guaranteed-missing path relies on this.
    EXPECT_FALSE(std::filesystem::exists(file));

    {
        std::ofstream out(file);
        ASSERT_TRUE(out.is_open()) << file.string();
        out << "value: 1\n";
    }
    ASSERT_TRUE(std::filesystem::exists(file));

    std::ifstream in(file);
    std::string line;
    ASSERT_TRUE(std::getline(in, line));
    EXPECT_EQ("value: 1", line);
}

// `dir / absolute` REPLACES dir rather than extending it, and `..` walks out —
// either would hand back a path OUTSIDE this process's root, which is the single
// thing this helper exists to make impossible. Both must fail loudly and stay
// inside the root; a silent escape would be worse than the bug being fixed.
TEST(TestTempDir, TempFileRejectsNamesThatEscapeTheRoot)
{
    const std::filesystem::path root = OloEngine::Tests::TempRoot();

    for (const std::string_view bad : {
             std::string_view{ "" },
#if defined(_WIN32)
             std::string_view{ "C:\\Windows\\System32\\drivers\\etc\\hosts" },
             std::string_view{ "\\escaped" },
#else
             std::string_view{ "/etc/passwd" },
#endif
             std::string_view{ ".." },
             std::string_view{ "../escaped.txt" },
             std::string_view{ "sub/../../escaped.txt" },
         })
    {
        // The rejection is itself an ADD_FAILURE, so swallow it and assert on the
        // path instead — otherwise this test fails by construction.
        std::filesystem::path got;
        EXPECT_NONFATAL_FAILURE(got = OloEngine::Tests::TempFile(bad), "TempFile()");

        const auto rel = std::filesystem::relative(got, root);
        EXPECT_FALSE(rel.empty()) << "'" << bad << "' produced " << got.string();
        EXPECT_EQ(std::string::npos, rel.string().find(".."))
            << "'" << bad << "' escaped the process root: " << got.string();
    }
}

TEST(TestTempDir, TempFileAcceptsAnOrdinaryRelativeName)
{
    const std::filesystem::path got = OloEngine::Tests::TempFile("plain.txt");
    EXPECT_EQ(OloEngine::Tests::TempDir(), got.parent_path());
    EXPECT_EQ("plain.txt", got.filename().string());
}

// -----------------------------------------------------------------------------
// StageFiles (TestStagedFiles.h): stages share one copy, never the source, and a
// case that changes a file after Unshare() changes only its own.
// -----------------------------------------------------------------------------
namespace
{
    void PutText(const std::filesystem::path& path, const std::string& text)
    {
        std::ofstream(path, std::ios::binary) << text;
    }

    [[nodiscard]] std::string TextOf(const std::filesystem::path& path)
    {
        std::ifstream in(path, std::ios::binary);
        return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
    }
} // namespace

TEST(TestStagedFiles, AnUnsharedFileChangesInItsOwnStageOnly)
{
    namespace fs = std::filesystem;
    const fs::path dir = OloEngine::Tests::TempDir();
    fs::create_directories(dir / "source" / "sub");
    PutText(dir / "source" / "a.txt", "first");
    PutText(dir / "source" / "sub" / "b.txt", "second");

    OloEngine::Tests::StageFiles(dir / "source", dir / "one");
    OloEngine::Tests::StageFiles(dir / "source", dir / "two");
    EXPECT_TRUE(fs::equivalent(dir / "one" / "a.txt", dir / "two" / "a.txt")) << "the stages copied the file";
    EXPECT_FALSE(fs::equivalent(dir / "one" / "a.txt", dir / "source" / "a.txt")) << "a stage links the source itself";

    OloEngine::Tests::Unshare(dir / "one" / "a.txt");
    PutText(dir / "one" / "a.txt", "changed");
    fs::remove(dir / "one" / "sub" / "b.txt");
    EXPECT_EQ(TextOf(dir / "one" / "a.txt"), "changed");
    EXPECT_EQ(TextOf(dir / "two" / "a.txt"), "first");
    EXPECT_EQ(TextOf(dir / "two" / "sub" / "b.txt"), "second");
    EXPECT_EQ(TextOf(dir / "source" / "a.txt"), "first");

    OloEngine::Tests::StageFiles(dir / "source", dir / "some", [](const fs::path& file)
                                 { return file == fs::path("sub") / "b.txt"; });
    EXPECT_FALSE(fs::exists(dir / "some" / "a.txt"));
    EXPECT_EQ(TextOf(dir / "some" / "sub" / "b.txt"), "second");
}

TEST(TestStagedFiles, AWriteThroughTheLinkFailsTheNextStageAndIsNotPassedOn)
{
    namespace fs = std::filesystem;
    const fs::path dir = OloEngine::Tests::TempDir();
    fs::create_directories(dir / "source");
    PutText(dir / "source" / "a.txt", "first");
    OloEngine::Tests::StageFiles(dir / "source", dir / "one");
    PutText(dir / "one" / "a.txt", "wrong"); // as long as the original, and at once

    EXPECT_NONFATAL_FAILURE(OloEngine::Tests::StageFiles(dir / "source", dir / "two"), "Call Unshare()");
    EXPECT_EQ(TextOf(dir / "two" / "a.txt"), "first");
}

// -----------------------------------------------------------------------------
// A value-parameterised case's gtest name contains a '/' (here
// "SanitizesNames/TestTempDirNaming.LeafIsFlat/0"). Unsanitised, that would turn
// one directory name into a nested path — silently on POSIX, and as an outright
// failure on Windows. This is the case that would have caught it.
// -----------------------------------------------------------------------------
class TestTempDirNaming : public ::testing::TestWithParam<int>
{
};

TEST_P(TestTempDirNaming, LeafIsFlatAndFilesystemSafe)
{
    const std::filesystem::path dir = OloEngine::Tests::TempDir();

    ASSERT_TRUE(std::filesystem::is_directory(dir)) << dir.string();
    EXPECT_EQ(OloEngine::Tests::TempRoot(), dir.parent_path())
        << "a '/' in the gtest case name leaked into the path as a directory separator";

    const std::string leaf = dir.filename().string();
    for (const char c : leaf)
    {
        const bool safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                          (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
        EXPECT_TRUE(safe) << "unsafe character '" << c << "' in leaf '" << leaf << "'";
    }
}

INSTANTIATE_TEST_SUITE_P(SanitizesNames, TestTempDirNaming, ::testing::Values(0, 1));
