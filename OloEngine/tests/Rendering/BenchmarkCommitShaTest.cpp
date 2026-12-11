// OLO_TEST_LAYER: unit
#include "OloEnginePCH.h"
#include <gtest/gtest.h>

// =============================================================================
// BenchmarkCommitShaTest — the commit SHA a benchmark's result.json records,
// read from the .git metadata rather than by running `git rev-parse HEAD`
// (issue #2007: a child process from the Windows-subsystem editor opened a
// console window in the middle of a timed capture, and _popen there can hang).
//
// Each case builds the git layout it names in its own temp dir: a checkout with
// a loose ref, packed refs, a detached HEAD, and a linked worktree whose `.git`
// is a `gitdir:` file with a `commondir`.
// =============================================================================

#include "TestTempDir.h"

#include "OloEngine/Renderer/Benchmark/BenchmarkCapture.h"

#include <filesystem>
#include <fstream>
#include <string>

using namespace OloEngine;        // NOLINT(google-build-using-namespace)
using namespace OloEngine::Tests; // NOLINT(google-build-using-namespace)
namespace fs = std::filesystem;

namespace
{
    constexpr const char* kShaA = "0123456789abcdef0123456789abcdef01234567";
    constexpr const char* kShaB = "fedcba9876543210fedcba9876543210fedcba98";

    void WriteText(const fs::path& path, const std::string& text)
    {
        fs::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << text;
    }
} // namespace

TEST(BenchmarkCommitSha, LooseRefFromASubdirectory)
{
    const fs::path repo = TempDir("loose");
    WriteText(repo / ".git" / "HEAD", "ref: refs/heads/main\n");
    WriteText(repo / ".git" / "refs" / "heads" / "main", std::string(kShaA) + "\n");
    fs::create_directories(repo / "OloEditor" / "assets");

    // The editor runs from OloEditor/: the lookup walks up to the checkout root.
    EXPECT_EQ(Benchmark::ReadCommitShaFromGitMetadata(repo / "OloEditor" / "assets"), kShaA);
}

TEST(BenchmarkCommitSha, PackedRefWithCrlfAndPeeledLines)
{
    const fs::path repo = TempDir("packed");
    WriteText(repo / ".git" / "HEAD", "ref: refs/heads/main\r\n");
    WriteText(repo / ".git" / "packed-refs", std::string("# pack-refs with: peeled fully-peeled sorted\r\n") +
                                                 kShaB + " refs/heads/other\r\n" + kShaA + " refs/heads/main\r\n" +
                                                 "^" + kShaB + "\r\n");

    EXPECT_EQ(Benchmark::ReadCommitShaFromGitMetadata(repo), kShaA);
}

// `git symbolic-ref refs/heads/alias refs/heads/main` writes a loose symbolic ref;
// a stale packed entry for the same name must not win over it.
TEST(BenchmarkCommitSha, LooseSymbolicRefWinsOverAStalePackedEntry)
{
    const fs::path repo = TempDir("symbolic");
    WriteText(repo / ".git" / "HEAD", "ref: refs/heads/alias\n");
    WriteText(repo / ".git" / "refs" / "heads" / "alias", "ref: refs/heads/main\n");
    WriteText(repo / ".git" / "refs" / "heads" / "main", std::string(kShaB) + "\n");
    WriteText(repo / ".git" / "packed-refs", std::string(kShaA) + " refs/heads/alias\n");

    EXPECT_EQ(Benchmark::ReadCommitShaFromGitMetadata(repo), kShaB);
}

TEST(BenchmarkCommitSha, MalformedLooseRefIsUnknownEvenWithAPackedEntry)
{
    const fs::path repo = TempDir("malformed-loose");
    WriteText(repo / ".git" / "HEAD", "ref: refs/heads/main\n");
    WriteText(repo / ".git" / "refs" / "heads" / "main", "garbage\n");
    WriteText(repo / ".git" / "packed-refs", std::string(kShaA) + " refs/heads/main\n");

    EXPECT_EQ(Benchmark::ReadCommitShaFromGitMetadata(repo), "unknown");
}

TEST(BenchmarkCommitSha, SymbolicRefCycleIsUnknown)
{
    const fs::path repo = TempDir("cycle");
    WriteText(repo / ".git" / "HEAD", "ref: refs/heads/a\n");
    WriteText(repo / ".git" / "refs" / "heads" / "a", "ref: refs/heads/b\n");
    WriteText(repo / ".git" / "refs" / "heads" / "b", "ref: refs/heads/a\n");

    EXPECT_EQ(Benchmark::ReadCommitShaFromGitMetadata(repo), "unknown");
}

TEST(BenchmarkCommitSha, DetachedHead)
{
    const fs::path repo = TempDir("detached");
    WriteText(repo / ".git" / "HEAD", std::string(kShaB) + "\n");
    EXPECT_EQ(Benchmark::ReadCommitShaFromGitMetadata(repo), kShaB);

    // A SHA-256 repository's object ids are 64 hex digits.
    const std::string sha256 = std::string(kShaA) + "0123456789abcdef01234567";
    WriteText(repo / ".git" / "HEAD", sha256 + "\n");
    EXPECT_EQ(Benchmark::ReadCommitShaFromGitMetadata(repo), sha256);
}

TEST(BenchmarkCommitSha, LinkedWorktreeReadsHeadLocallyAndRefsFromTheCommonDir)
{
    const fs::path root = TempDir("worktree");
    const fs::path common = root / "main" / ".git";
    const fs::path worktreeGitDir = common / "worktrees" / "feature";
    WriteText(common / "refs" / "heads" / "feature", std::string(kShaB) + "\n");
    WriteText(worktreeGitDir / "HEAD", "ref: refs/heads/feature\n");
    WriteText(worktreeGitDir / "commondir", "../..\n");
    WriteText(root / "feature" / ".git", "gitdir: " + worktreeGitDir.generic_string() + "\n");

    EXPECT_EQ(Benchmark::ReadCommitShaFromGitMetadata(root / "feature"), kShaB);
}

TEST(BenchmarkCommitSha, UnknownWhenTheRefIsMissingOrMalformed)
{
    const fs::path repo = TempDir("broken");
    WriteText(repo / ".git" / "HEAD", "ref: refs/heads/gone\n");
    EXPECT_EQ(Benchmark::ReadCommitShaFromGitMetadata(repo), "unknown");

    WriteText(repo / ".git" / "HEAD", "not-a-sha\n");
    EXPECT_EQ(Benchmark::ReadCommitShaFromGitMetadata(repo), "unknown");
}

// The test binary normally runs from inside this repository, so the real lookup
// finds a SHA; a run from an export with no .git above it has nothing to read.
TEST(BenchmarkCommitSha, TheRunningCheckoutHasACommit)
{
    fs::path dotGit;
    for (fs::path dir = fs::current_path(); !dir.empty(); dir = dir.parent_path())
    {
        if (fs::exists(dir / ".git"))
        {
            dotGit = dir / ".git";
            break;
        }
        if (dir == dir.parent_path())
            break;
    }
    if (dotGit.empty())
    {
        GTEST_SKIP() << "no .git above " << fs::current_path().string();
    }

    const std::string sha = Benchmark::QueryCommitShaViaGit();
    if (sha == "unknown")
    {
        // A reftable checkout is the documented unsupported layout: git keeps a stub
        // HEAD naming refs/heads/.invalid and the real refs in reftable/.
        fs::path gitDir = dotGit;
        if (fs::is_regular_file(dotGit))
        {
            std::ifstream pointer(dotGit);
            std::string line;
            std::getline(pointer, line);
            gitDir = fs::path(line.substr(line.find(' ') + 1));
        }
        std::ifstream headFile(gitDir / "HEAD");
        std::string head;
        std::getline(headFile, head);
        if (head.starts_with("ref: refs/heads/.invalid"))
        {
            GTEST_SKIP() << "reftable ref storage is not read";
        }
    }
    EXPECT_TRUE(sha.size() == 40u || sha.size() == 64u) << sha;
}
