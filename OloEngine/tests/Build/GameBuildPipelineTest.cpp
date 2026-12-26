#include "OloEnginePCH.h"

// OLO_TEST_LAYER: unit
// =============================================================================
// GameBuildPipelineTest — unit test (headless, no GL, no active project).
//
// Pins the target-platform contract added for issue #891: the platform a
// build is produced for is now a declared GameBuildSettings field rather than
// an accident of whatever host happens to run the pipeline, every
// host-specific naming convention derives from it, and asking for a target
// this host cannot produce fails loudly — before any output directory is
// created — instead of copying a host executable into a folder shaped for a
// different OS.
// =============================================================================

#include <gtest/gtest.h>
#include "TestTempDir.h"

#include "OloEngine/Build/GameBuildPipeline.h"
#include "OloEngine/Build/GameBuildSettings.h"
#include "OloEngine/Build/LinuxDesktopLauncher.h"
#include "OloEngine/Renderer/PipelineManifest.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace OloEngine;

namespace
{
    // The one platform this host's IsBuildTargetSupportedOnThisHost must
    // reject — there are only two enumerators today, so "not the host" is
    // unambiguous.
    BuildTargetPlatform NonHostPlatform()
    {
        return GetHostBuildPlatform() == BuildTargetPlatform::Windows
                   ? BuildTargetPlatform::Linux
                   : BuildTargetPlatform::Windows;
    }

    std::string ReadTextFile(const std::filesystem::path& path)
    {
        std::ifstream input(path, std::ios::binary);
        return { std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
    }

    void WritePngSignature(const std::filesystem::path& path)
    {
        constexpr std::array<unsigned char, 8> signature{ 0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a };
        std::ofstream output(path, std::ios::binary);
        output.write(reinterpret_cast<const char*>(signature.data()), static_cast<std::streamsize>(signature.size()));
    }

    // A binary glTF holding only its JSON chunk: the 12-byte header (magic,
    // version 2, total length) and one chunk (length, type "JSON", the text
    // padded with spaces to a multiple of four), all little-endian.
    void WriteGlb(const std::filesystem::path& path, std::string json)
    {
        json.resize((json.size() + 3u) & ~sizet{ 3 }, ' ');
        const auto word = [](std::ofstream& out, u32 value)
        {
            const std::array<char, 4> bytes{ static_cast<char>(value & 0xffu), static_cast<char>((value >> 8) & 0xffu),
                                             static_cast<char>((value >> 16) & 0xffu), static_cast<char>((value >> 24) & 0xffu) };
            out.write(bytes.data(), 4);
        };
        std::ofstream output(path, std::ios::binary);
        word(output, 0x46546C67u); // "glTF"
        word(output, 2u);
        word(output, static_cast<u32>(12u + 8u + json.size()));
        word(output, static_cast<u32>(json.size()));
        word(output, 0x4E4F534Au); // "JSON"
        output.write(json.data(), static_cast<std::streamsize>(json.size()));
    }

#ifdef OLO_PLATFORM_LINUX
    std::string ShellQuote(const std::filesystem::path& path)
    {
        std::string quoted{ "'" };
        for (const auto character : path.string())
        {
            if (character == '\'')
            {
                quoted += "'\"'\"'";
            }
            else
            {
                quoted += character;
            }
        }
        return quoted + "'";
    }
#endif
} // namespace

// A package ships what this machine's sessions drew (#1345), as the lead-time
// seed of its first launch; a machine that never drew on Vulkan ships none,
// and the runtime then requests from its pass declarations alone (#1669).
TEST(GameBuildPipelineTest, PipelineManifestStagesThisMachinesManifest)
{
    const auto root = OloEngine::Tests::TempDir("pso-manifest-stage");
    PipelineSignature gbuffer;
    gbuffer.ColorCount = 1;
    gbuffer.ColorFormats[0] = 97;
    gbuffer.DepthFormat = 126;
    const auto destination = root / "package" / "assets" / "PipelineManifest.yaml";

    // No machine manifest: nothing ships, and that is not a problem.
    auto staged = StagePipelineManifest(root / "no-machine.yaml", destination);
    EXPECT_FALSE(staged.Written);
    EXPECT_EQ(staged.Keys, 0u);
    EXPECT_TRUE(staged.Problem.empty() && staged.WriteError.empty());
    EXPECT_FALSE(std::filesystem::exists(destination));

    PipelineManifest machine;
    machine.BeginSession();
    (void)machine.Record("PBR", 0x11, gbuffer, "forward/msaa1/native/oit1");
    (void)machine.Record("PBR", 0x11, gbuffer, "deferred/msaa1/native/oit1");
    (void)machine.Record("Sky", 0x11, gbuffer, "forward/msaa1/native/oit1");
    std::ofstream(root / "machine.yaml", std::ios::binary) << machine.Serialize();
    staged = StagePipelineManifest(root / "machine.yaml", destination);
    ASSERT_TRUE(staged.Written) << staged.WriteError;
    EXPECT_TRUE(staged.Problem.empty()) << staged.Problem;
    EXPECT_EQ(staged.Keys, 2u);
    const auto parsed = PipelineManifest::Parse(ReadTextFile(destination));
    ASSERT_TRUE(parsed.has_value());
    const auto pbr = parsed->EntriesFor("PBR", 0x11, "");
    ASSERT_EQ(pbr.Num(), 1);
    EXPECT_TRUE(pbr[0]->SeenUnder("forward/msaa1/native/oit1"));
    EXPECT_TRUE(pbr[0]->SeenUnder("deferred/msaa1/native/oit1"));
    EXPECT_EQ(parsed->EntriesFor("Sky", 0x11, "").Num(), 1);
}

// A broken manifest must not cost the build, and must not disappear silently:
// nothing is staged from it, and the problem names the file.
TEST(GameBuildPipelineTest, PipelineManifestStagingReportsABrokenManifestAndStagesNothingFromIt)
{
    const auto root = OloEngine::Tests::TempDir("pso-manifest-broken");
    std::ofstream(root / "broken.yaml", std::ios::binary) << "PipelineManifest: [not, a, map]";
    const auto destination = root / "package" / "assets" / "PipelineManifest.yaml";

    const auto staged = StagePipelineManifest(root / "broken.yaml", destination);
    EXPECT_FALSE(staged.Written);
    EXPECT_NE(staged.Problem.find("left out"), std::string::npos) << staged.Problem;
    EXPECT_NE(staged.Problem.find("broken.yaml"), std::string::npos) << staged.Problem;
    EXPECT_TRUE(staged.WriteError.empty());
    EXPECT_FALSE(std::filesystem::exists(destination));
}

TEST(GameBuildPipelineTest, ManagedAssemblyStagesMatchingSymbols)
{
    const auto root = OloEngine::Tests::TempDir("managed-assembly-symbols");
    const auto source = root / "Game.dll";
    const auto destination = root / "package" / "Game.dll";
    std::ofstream(source, std::ios::binary) << "managed DLL";
    std::ofstream(root / "Game.pdb", std::ios::binary) << "BSJB portable PDB";
    std::string error;
    ASSERT_TRUE(StageManagedAssembly(source, destination, error)) << error;
    EXPECT_EQ(ReadTextFile(destination), "managed DLL");
    EXPECT_EQ(ReadTextFile(root / "package" / "Game.pdb"), "BSJB portable PDB");
}

TEST(GameBuildPipelineTest, ManagedAssemblyWithoutSymbolsRemovesStalePdb)
{
    const auto root = OloEngine::Tests::TempDir("managed-assembly-no-symbols");
    const auto source = root / "Game.dll";
    const auto destination = root / "package" / "Game.dll";
    std::filesystem::create_directories(destination.parent_path());
    std::ofstream(source, std::ios::binary) << "new managed DLL";
    std::ofstream(root / "package" / "Game.pdb", std::ios::binary) << "stale PDB";
    std::string error;
    ASSERT_TRUE(StageManagedAssembly(source, destination, error)) << error;
    EXPECT_EQ(ReadTextFile(destination), "new managed DLL");
    EXPECT_FALSE(std::filesystem::exists(root / "package" / "Game.pdb"));
    // Missing optional symbols remain a success on a fresh/repeated staging run.
    EXPECT_TRUE(StageManagedAssembly(source, destination, error)) << error;
}

TEST(GameBuildPipelineTest, ManagedAssemblyReportsSymbolCopyFailure)
{
    const auto root = OloEngine::Tests::TempDir("managed-assembly-symbol-failure");
    const auto source = root / "Game.dll";
    const auto destination = root / "package" / "Game.dll";
    std::ofstream(source, std::ios::binary) << "managed DLL";
    std::ofstream(root / "Game.pdb", std::ios::binary) << "BSJB portable PDB";
    std::filesystem::create_directories(root / "package" / "Game.pdb");
    std::string error;
    EXPECT_FALSE(StageManagedAssembly(source, destination, error));
    EXPECT_NE(error.find("managed symbols"), std::string::npos) << error;
}

TEST(GameBuildPipelineTest, ManagedAssemblyReportsMissingDll)
{
    const auto root = OloEngine::Tests::TempDir("managed-assembly-missing");
    std::string error;
    EXPECT_FALSE(StageManagedAssembly(root / "Missing.dll", root / "package" / "Missing.dll", error));
    EXPECT_NE(error.find("managed assembly"), std::string::npos) << error;
}

TEST(GameBuildPipelineTest, LinuxLauncherAndIconStayInsideAMovedPackage)
{
    const auto testRoot = OloEngine::Tests::TempDir("linux-launcher-relocation");
    const auto originalPackage = testRoot / "authoring output $`" / "Portable Game";
    const auto movedPackage = testRoot / "moved ä distribution %$`" / "Portable Game";
    std::filesystem::create_directories(originalPackage);

    const auto executable = originalPackage / "Portable Game";
    std::ofstream(executable) << "runtime";
    const auto selectedIcon = testRoot / "selected icon.png";
    WritePngSignature(selectedIcon);

    LinuxDesktopLauncherArtifacts artifacts;
    std::string errorMessage;
    ASSERT_TRUE(StageLinuxDesktopLauncher(executable, selectedIcon, "Portable Game", artifacts, errorMessage))
        << errorMessage;

    const auto desktopRelative = std::filesystem::relative(artifacts.DesktopEntryPath, originalPackage);
    const auto wrapperRelative = std::filesystem::relative(artifacts.WrapperScriptPath, originalPackage);
    const auto iconRelative = std::filesystem::relative(artifacts.PackagedIconPath, originalPackage);

    std::filesystem::create_directories(movedPackage.parent_path());
    std::filesystem::rename(originalPackage, movedPackage);

    const auto movedDesktop = movedPackage / desktopRelative;
    const auto movedWrapper = movedPackage / wrapperRelative;
    const auto movedIcon = movedPackage / iconRelative;
    ASSERT_TRUE(std::filesystem::exists(movedDesktop));
    ASSERT_TRUE(std::filesystem::exists(movedWrapper));
    ASSERT_TRUE(std::filesystem::exists(movedIcon));
    EXPECT_EQ(ReadTextFile(movedIcon), ReadTextFile(selectedIcon));

    const auto desktopText = ReadTextFile(movedDesktop);
    EXPECT_EQ(desktopText.find(originalPackage.string()), std::string::npos);
    EXPECT_NE(desktopText.find("Exec=/bin/sh -c"), std::string::npos);
    EXPECT_NE(desktopText.find(" olo-launcher %k"), std::string::npos);
    EXPECT_EQ(desktopText.find("Icon="), std::string::npos)
        << "A portable entry cannot use a stale absolute Icon= before its wrapper derives the moved path.";

    const auto wrapperText = ReadTextFile(movedWrapper);
    EXPECT_EQ(wrapperText.find(originalPackage.string()), std::string::npos);
    EXPECT_NE(wrapperText.find("launcher_dir"), std::string::npos);
    EXPECT_NE(wrapperText.find("Portable Game"), std::string::npos);
    EXPECT_NE(wrapperText.find("icons/game-icon.png"), std::string::npos);
    EXPECT_NE(wrapperText.find("temporary_entry"), std::string::npos);
}

TEST(GameBuildPipelineTest, LinuxLauncherRejectsMissingAndUnsupportedIcons)
{
    const auto testRoot = OloEngine::Tests::TempDir("linux-launcher-invalid-icon");
    const auto executable = testRoot / "Game";
    std::ofstream(executable) << "runtime";

    LinuxDesktopLauncherArtifacts artifacts;
    std::string errorMessage;
    EXPECT_FALSE(StageLinuxDesktopLauncher(executable, testRoot / "missing.png", "Game", artifacts, errorMessage));
    EXPECT_NE(errorMessage.find("not found"), std::string::npos);

    const auto unsupportedIcon = testRoot / "icon.ico";
    std::ofstream(unsupportedIcon) << "not a Linux icon";
    errorMessage.clear();
    EXPECT_FALSE(StageLinuxDesktopLauncher(executable, unsupportedIcon, "Game", artifacts, errorMessage));
    EXPECT_NE(errorMessage.find("PNG, SVG, or XPM"), std::string::npos);

    const auto corruptPng = testRoot / "corrupt.png";
    std::ofstream(corruptPng) << "not a PNG";
    errorMessage.clear();
    EXPECT_FALSE(StageLinuxDesktopLauncher(executable, corruptPng, "Game", artifacts, errorMessage));
    EXPECT_NE(errorMessage.find("does not match"), std::string::npos);
}

TEST(GameBuildPipelineTest, LinuxLauncherAllowsAnEmptyIconAndOverwritesPackagedIcons)
{
    const auto testRoot = OloEngine::Tests::TempDir("linux-launcher-regeneration");
    const auto executable = testRoot / "Game";
    std::ofstream(executable) << "runtime";

    LinuxDesktopLauncherArtifacts emptyArtifacts;
    std::string errorMessage;
    ASSERT_TRUE(StageLinuxDesktopLauncher(executable, {}, "Game", emptyArtifacts, errorMessage)) << errorMessage;
    EXPECT_TRUE(emptyArtifacts.PackagedIconPath.empty());
    EXPECT_EQ(ReadTextFile(emptyArtifacts.DesktopEntryPath).find("Icon="), std::string::npos);

    const auto icon = testRoot / "icon.PNG";
    WritePngSignature(icon);
    LinuxDesktopLauncherArtifacts firstArtifacts;
    ASSERT_TRUE(StageLinuxDesktopLauncher(executable, icon, "Game", firstArtifacts, errorMessage)) << errorMessage;
    EXPECT_EQ(firstArtifacts.PackagedIconPath.filename(), "game-icon.png");

    std::ofstream(icon, std::ios::binary | std::ios::app) << "replacement";
    LinuxDesktopLauncherArtifacts secondArtifacts;
    ASSERT_TRUE(StageLinuxDesktopLauncher(executable, icon, "Game", secondArtifacts, errorMessage)) << errorMessage;
    EXPECT_EQ(firstArtifacts.PackagedIconPath, secondArtifacts.PackagedIconPath);
    EXPECT_EQ(ReadTextFile(secondArtifacts.PackagedIconPath), ReadTextFile(icon));
}

TEST(GameBuildPipelineTest, LinuxLauncherExecutesFromARelocatedPackage)
{
#ifndef OLO_PLATFORM_LINUX
    GTEST_SKIP() << "Requires a Linux shell and filesystem permissions.";
#else
    const auto testRoot = OloEngine::Tests::TempDir("linux-launcher-execution");
    const auto sourcePackage = testRoot / "source package";
    const auto movedPackage = testRoot / "moved package";
    std::filesystem::create_directories(sourcePackage);

    const auto executable = sourcePackage / "Game";
    std::ofstream(executable) << "#!/bin/sh\nprintf launched > \"$0.launched\"\n";
    std::filesystem::permissions(executable, std::filesystem::perms::owner_exec, std::filesystem::perm_options::add);
    const auto icon = testRoot / "icon.png";
    WritePngSignature(icon);

    LinuxDesktopLauncherArtifacts artifacts;
    std::string errorMessage;
    ASSERT_TRUE(StageLinuxDesktopLauncher(executable, icon, "Game", artifacts, errorMessage)) << errorMessage;
    std::filesystem::permissions(artifacts.DesktopEntryPath, std::filesystem::perms::owner_exec, std::filesystem::perm_options::add);
    std::filesystem::permissions(artifacts.WrapperScriptPath, std::filesystem::perms::owner_exec, std::filesystem::perm_options::add);
    std::filesystem::rename(sourcePackage, movedPackage);

    const auto movedDesktop = movedPackage / artifacts.DesktopEntryPath.filename();
    const auto movedIcon = movedPackage / "icons/game-icon.png";
    const auto bootstrap = "/bin/sh -c 'exec \"$(dirname -- \"$1\")/OloGameLauncher.sh\"' olo-launcher " + ShellQuote(movedDesktop);
    ASSERT_EQ(std::system(bootstrap.c_str()), 0);
    EXPECT_TRUE(std::filesystem::exists(movedPackage / "Game.launched"));
    EXPECT_NE(ReadTextFile(movedDesktop).find("Icon=" + movedIcon.string()), std::string::npos);
    EXPECT_NE(std::filesystem::status(movedDesktop).permissions() & std::filesystem::perms::owner_exec,
              std::filesystem::perms::none);

    if (std::system("command -v desktop-file-validate >/dev/null 2>&1") == 0)
    {
        EXPECT_EQ(std::system(("desktop-file-validate " + ShellQuote(movedDesktop)).c_str()), 0);
    }
#endif
}

TEST(GameBuildPipelineTest, DefaultSettingsTargetTheHostPlatform)
{
    GameBuildSettings settings;
    EXPECT_EQ(settings.TargetPlatform, GetHostBuildPlatform())
        << "a freshly constructed GameBuildSettings should default to the platform it's running on.";
}

TEST(GameBuildPipelineTest, OnlyTheHostPlatformIsSupported)
{
    // No cross-compilation toolchain exists — the host platform is the only
    // platform it can ever be true for.
    EXPECT_TRUE(IsBuildTargetSupportedOnThisHost(GetHostBuildPlatform()));

    EXPECT_FALSE(IsBuildTargetSupportedOnThisHost(NonHostPlatform()));
}

TEST(GameBuildPipelineTest, HostExecutableNamingIsPlatformSpecific)
{
    EXPECT_EQ(GetHostExecutableFileName("OloRuntime", BuildTargetPlatform::Windows), "OloRuntime.exe");
    EXPECT_EQ(GetHostExecutableFileName("OloRuntime", BuildTargetPlatform::Linux), "OloRuntime");
    EXPECT_EQ(GetHostExecutableFileName("MyGame", BuildTargetPlatform::Windows), "MyGame.exe");
    EXPECT_EQ(GetHostExecutableFileName("MyGame", BuildTargetPlatform::Linux), "MyGame");
}

TEST(GameBuildPipelineTest, CSharpScriptingIsWindowsOnly)
{
    // The engine links the Mono runtime only on Windows, so C# scripting cannot
    // be shipped on a non-Windows target regardless of what a build's other
    // settings ask for.
    EXPECT_TRUE(IsScriptingAvailableOnPlatform(BuildTargetPlatform::Windows));
    EXPECT_FALSE(IsScriptingAvailableOnPlatform(BuildTargetPlatform::Linux));
}

TEST(GameBuildPipelineTest, WindowsStagesEveryDynamicLibraryBesideTheRuntime)
{
    const auto runtimeDir = OloEngine::Tests::TempDir("runtime-dependencies");
    const auto outputDir = OloEngine::Tests::TempDir("staged-dependencies");
    std::filesystem::create_directories(runtimeDir);
    std::filesystem::create_directories(outputDir);

    const std::array expectedNames{
        "avcodec-61.dll",
        "steam_api64.dll",
        "future-runtime-dependency.DLL",
    };
    for (const auto* name : expectedNames)
    {
        std::ofstream(runtimeDir / name) << name;
    }
    std::ofstream(runtimeDir / "OloRuntime.exe") << "runtime";
    std::ofstream(runtimeDir / "avcodec.lib") << "import library";
    std::ofstream(runtimeDir / "avcodec-61.dll.LICENSE.txt") << "runtime notice";
    std::ofstream(runtimeDir / "unshipped.dll.LICENSE.txt") << "unrelated notice";

    sizet copiedCount = 0;
    std::string errorMessage;
    ASSERT_TRUE(StageRuntimeDependencyLibraries(
        BuildTargetPlatform::Windows, runtimeDir, outputDir, copiedCount, errorMessage))
        << errorMessage;

    EXPECT_EQ(copiedCount, expectedNames.size());
    for (const auto* name : expectedNames)
    {
        EXPECT_TRUE(std::filesystem::exists(outputDir / name)) << name;
    }
    EXPECT_FALSE(std::filesystem::exists(outputDir / "OloRuntime.exe"));
    EXPECT_FALSE(std::filesystem::exists(outputDir / "avcodec.lib"));
    std::ifstream notice(outputDir / "avcodec-61.dll.LICENSE.txt");
    ASSERT_TRUE(notice);
    std::string text;
    std::getline(notice, text);
    EXPECT_EQ(text, "runtime notice");
    EXPECT_FALSE(std::filesystem::exists(outputDir / "unshipped.dll.LICENSE.txt"));
}

TEST(GameBuildPipelineTest, LocaleTablesReachThePlayerAssetDirectory)
{
    const auto assets = OloEngine::Tests::TempDir("locale-source");
    const auto output = OloEngine::Tests::TempDir("package") / "Assets";
    std::filesystem::create_directories(assets / "localization");
    std::ofstream(assets / "localization/en.ololocale") << "locale: en\nstrings:\n  hud: 'Time {value}'\n";
    sizet count = 0;
    std::string error;
    ASSERT_TRUE(StageProjectRuntimeAssets(assets, output, count, error)) << error;
    EXPECT_EQ(count, 1u);
    EXPECT_TRUE(std::filesystem::is_regular_file(output / "localization/en.ololocale"));
    EXPECT_FALSE(std::filesystem::exists(output / "assets/localization"));
}

TEST(GameBuildPipelineTest, LooseRuntimeTexturesPreserveTheirProjectRelativePaths)
{
    const auto projectAssets = OloEngine::Tests::TempDir("project-assets");
    const auto outputAssets = OloEngine::Tests::TempDir("output-assets");
    std::filesystem::create_directories(projectAssets / "Textures" / "Menu");
    std::filesystem::create_directories(projectAssets / "Models" / "Boat");

    const std::array expectedPaths{
        std::filesystem::path{ "Textures/Menu/background.png" },
        std::filesystem::path{ "Models/Boat/albedo.JPG" },
    };
    for (const auto& path : expectedPaths)
    {
        std::ofstream(projectAssets / path) << path.generic_string();
    }
    std::ofstream(projectAssets / "Textures/Menu/readme.txt") << "not a texture";

    sizet copiedCount = 0;
    std::string errorMessage;
    ASSERT_TRUE(StageProjectRuntimeAssets(projectAssets, outputAssets, copiedCount, errorMessage))
        << errorMessage;

    EXPECT_EQ(copiedCount, expectedPaths.size());
    for (const auto& path : expectedPaths)
    {
        EXPECT_TRUE(std::filesystem::exists(outputAssets / path)) << path;
    }
    EXPECT_FALSE(std::filesystem::exists(outputAssets / "Textures/Menu/readme.txt"));
}

// #1732: a loose texture is staged whether or not a scene references it, so its
// licence notice must come with it; a folder with a notice and no texture ships
// nothing.
TEST(GameBuildPipelineTest, LooseRuntimeTexturesCarryTheirLicenceNotices)
{
    const auto projectAssets = OloEngine::Tests::TempDir("notice-assets");
    const auto outputAssets = OloEngine::Tests::TempDir("notice-output");
    std::filesystem::create_directories(projectAssets / "Terrain/Unreferenced");
    std::filesystem::create_directories(projectAssets / "Docs");
    std::ofstream(projectAssets / "Terrain/Unreferenced/height.png") << "png";
    std::ofstream(projectAssets / "Terrain/Unreferenced/NOTICE.txt") << "the 6(b) notice";
    std::ofstream(projectAssets / "Terrain/Unreferenced/License.txt") << "any case is a notice";
    std::ofstream(projectAssets / "Docs/LICENSE") << "no texture here";
    // An unrelated dangling link beside the texture is not a notice and must
    // not fail the staging (where the filesystem lets the test make one).
    std::error_code linkEc;
    std::filesystem::create_symlink(projectAssets / "Terrain/Unreferenced/missing.bin",
                                    projectAssets / "Terrain/Unreferenced/unused.bin", linkEc);

    sizet copiedCount = 0;
    std::string errorMessage;
    ASSERT_TRUE(StageProjectRuntimeAssets(projectAssets, outputAssets, copiedCount, errorMessage)) << errorMessage;
    EXPECT_EQ(copiedCount, 1u);
    EXPECT_TRUE(std::filesystem::is_regular_file(outputAssets / "Terrain/Unreferenced/NOTICE.txt"));
    EXPECT_TRUE(std::filesystem::is_regular_file(outputAssets / "Terrain/Unreferenced/License.txt"));
    EXPECT_FALSE(std::filesystem::exists(outputAssets / "Docs/LICENSE"));
}

TEST(GameBuildPipelineTest, CookedContentDoesNotHideAnAliasedTexturesNoticeConflict)
{
    namespace fs = std::filesystem;
    const auto assets = OloEngine::Tests::TempDir("cooked-and-aliased-assets");
    const auto output = OloEngine::Tests::TempDir("cooked-and-aliased-package") / "Assets";
    fs::create_directories(assets / "A");
    fs::create_directories(assets / "B");
    std::ofstream(assets / "A/a.olocontent") << "Definitions: []\n";
    std::ofstream(assets / "A/NOTICE.txt") << "terms for A's files";
    std::ofstream(assets / "B/NOTICE.txt") << "different terms for B's files";
    WritePngSignature(assets / "B/z.png");
    std::error_code symlinkError;
    fs::create_symlink(assets / "B/z.png", assets / "A/z.png", symlinkError);
    if (symlinkError)
        GTEST_SKIP() << "this filesystem cannot create the texture symlink: " << symlinkError.message();

    sizet copiedCount = 0;
    std::string error;
    EXPECT_FALSE(StageProjectRuntimeAssets(assets, output, copiedCount, error));
    EXPECT_NE(error.find("Assets/B/NOTICE.txt"), std::string::npos) << error;
}

// Two different licence notices staged at one case-insensitive path would ship
// one and drop the other's terms: the staging fails. Identical notices are one.
TEST(GameBuildPipelineTest, ConflictingLicenceNoticesFailTheStaging)
{
    namespace fs = std::filesystem;
    const auto run = [](std::string_view tag, std::string_view projectNotice, std::string_view engineNotice,
                        std::string& errorMessage)
    {
        // Fresh directories per run: the second must not find the first's output.
        const auto project = OloEngine::Tests::TempDir(std::string("notice-project-") + std::string(tag));
        const auto engine = OloEngine::Tests::TempDir(std::string("notice-engine-") + std::string(tag));
        const auto output = OloEngine::Tests::TempDir(std::string("notice-out-") + std::string(tag));
        fs::create_directories(project / "Assets/Scenes");
        fs::create_directories(project / "Assets/Shared");
        fs::create_directories(engine / "assets/shared");
        WritePngSignature(project / "Assets/Shared/a.png");
        WritePngSignature(engine / "assets/shared/b.png");
        std::ofstream(project / "Assets/Shared/LICENSE.txt") << projectNotice;
        std::ofstream(engine / "assets/shared/LICENSE.txt") << engineNotice;
        const fs::path scene = project / "Assets/Scenes/Two.olo";
        std::ofstream(scene) << "Scene: Two.olo\n"
                                "Entities:\n"
                                "  - Entity: 1\n"
                                "    MaterialA: Assets/Shared/a.png\n"
                                "    MaterialB: assets/shared/b.png\n";
        sizet copiedCount = 0;
        std::vector<std::string> unresolved;
        return StageSceneReferencedContent({ scene }, project, "Assets", engine, output, copiedCount, unresolved,
                                           errorMessage);
    };
    std::string errorMessage;
    EXPECT_FALSE(run("different", "CC-BY 4.0, credit A", "CC-BY 4.0, credit B", errorMessage));
    EXPECT_NE(errorMessage.find("LICENSE.txt"), std::string::npos) << errorMessage;
    errorMessage.clear();
    EXPECT_TRUE(run("same", "the same terms", "the same terms", errorMessage)) << errorMessage;
}

// Two folders whose content lands at one stored folder (a project model and an
// engine-root model's material in Assets/Shared): their different notices meet
// at one stored path in the same pass and fail, whatever the queue's order.
TEST(GameBuildPipelineTest, ConflictingNoticesFromTwoSourceFoldersFailTheStaging)
{
    namespace fs = std::filesystem;
    const auto project = OloEngine::Tests::TempDir("two-folders-project");
    const auto engine = OloEngine::Tests::TempDir("two-folders-engine");
    const auto output = OloEngine::Tests::TempDir("two-folders-out");
    fs::create_directories(project / "Assets/Scenes");
    fs::create_directories(project / "Assets/Shared");
    fs::create_directories(engine / "Assets/Shared");
    std::ofstream(project / "Assets/Shared/a.obj") << "v 0 0 0\n";
    std::ofstream(project / "Assets/Shared/LICENSE.txt") << "the project model's terms";
    std::ofstream(engine / "tree.obj") << "mtllib Assets/Shared/b.mtl\nv 0 0 0\n";
    std::ofstream(engine / "Assets/Shared/b.mtl") << "newmtl b\n";
    std::ofstream(engine / "Assets/Shared/LICENSE.txt") << "the engine material's terms";
    const fs::path scene = project / "Assets/Scenes/Both.olo";
    std::ofstream(scene) << "Scene: Both.olo\nEntities:\n  - Entity: 1\n    ModelComponent:\n      FilePath: Assets/Shared/a.obj\n"
                            "  - Entity: 2\n    LooseModel: tree.obj\n";
    sizet copiedCount = 0;
    std::vector<std::string> unresolved;
    std::string errorMessage;
    EXPECT_FALSE(StageSceneReferencedContent({ scene }, project, "Assets", engine, output, copiedCount, unresolved,
                                             errorMessage));
    EXPECT_NE(errorMessage.find("LICENSE.txt"), std::string::npos) << errorMessage;
}

// The same, across the two staging passes: the loose-texture pass stages a
// project notice first, then a scene-referenced engine model brings a different
// one to the same case-insensitive path.
TEST(GameBuildPipelineTest, ConflictingLicenceNoticesFailAcrossStagingPasses)
{
    namespace fs = std::filesystem;
    const auto project = OloEngine::Tests::TempDir("passes-project");
    const auto engine = OloEngine::Tests::TempDir("passes-engine");
    const auto output = OloEngine::Tests::TempDir("passes-out");
    fs::create_directories(project / "Assets/Scenes");
    fs::create_directories(project / "Assets/Shared");
    fs::create_directories(engine / "assets/shared");
    WritePngSignature(project / "Assets/Shared/unreferenced.png");
    std::ofstream(project / "Assets/Shared/LICENSE.txt") << "the project's terms";
    WritePngSignature(engine / "assets/shared/model.png");
    std::ofstream(engine / "assets/shared/LICENSE.txt") << "the engine content's terms";
    const fs::path scene = project / "Assets/Scenes/One.olo";
    std::ofstream(scene) << "Scene: One.olo\nEntities:\n  - Entity: 1\n    Material: assets/shared/model.png\n";

    sizet copiedCount = 0;
    std::string errorMessage;
    ASSERT_TRUE(StageProjectRuntimeAssets(project / "Assets", output / "Assets", copiedCount, errorMessage)) << errorMessage;
    ASSERT_TRUE(fs::is_regular_file(output / "Assets/Shared/LICENSE.txt"));
    std::vector<std::string> unresolved;
    EXPECT_FALSE(StageSceneReferencedContent({ scene }, project, "Assets", engine, output, copiedCount, unresolved,
                                             errorMessage));
    EXPECT_NE(errorMessage.find("LICENSE.txt"), std::string::npos) << errorMessage;
}

// Issue #1392: a foliage layer opens its MeshPath from disk, not from the pack,
// so a packaged game without the .obj (and the .mtl and textures it pulls in)
// drew every authored plant as a flat card. The staging follows a scene's path
// scalars and each staged file's own references, and nothing else.
TEST(GameBuildPipelineTest, SceneReferencedContentStagesEveryFileAScenePathOpens)
{
    namespace fs = std::filesystem;
    // The project sits one level down so its "../" reference lands in this
    // case's own scratch directory.
    const auto project = OloEngine::Tests::TempDir("scene-refs") / "project";
    const auto engine = OloEngine::Tests::TempDir("scene-refs-engine");
    const auto output = OloEngine::Tests::TempDir("scene-refs-output");
    fs::create_directories(project / "Assets/Scenes");
    fs::create_directories(project / "Assets/Models/Plant/Textures");
    fs::create_directories(project / "Assets/Models/Rock");
    fs::create_directories(project / "Assets/Models/Unused");
    fs::create_directories(project / "Assets/Skies/Day");
    fs::create_directories(engine / "assets/textures");

    std::ofstream(project / "Assets/Models/Plant/plant.obj") << "# plant\nmtllib plant.mtl bark.mtl\nv 0 0 0\n";
    std::ofstream(project / "Assets/Models/Plant/bark.mtl") << "newmtl bark\nrefl -type sphere -mm 0 1 Textures/chrome.png\n";
    WritePngSignature(project / "Assets/Models/Plant/Textures/chrome.png");
    // A one-part working-directory value and the library beside it.
    std::ofstream(engine / "tree.obj") << "mtllib tree.mtl\nv 0 0 0\n";
    std::ofstream(engine / "tree.mtl") << "newmtl tree\n";
    std::ofstream(project / "Assets/Models/Plant/plant.mtl")
        << "newmtl leaves\nmap_Kd -s 1 1 1 Textures/leaves big.png\nmap_Bump -bm 0.5 Textures/leaves_n.png\n";
    WritePngSignature(project / "Assets/Models/Plant/Textures/leaves big.png");
    // Resolved against the working directory, like ResolveContentPath does.
    fs::create_directories(engine / "Resources/Icons");
    WritePngSignature(engine / "Resources/Icons/marker.png");
    // One path, two files: "Assets/" and "assets/" are one directory in a
    // Windows package.
    fs::create_directories(project / "Assets/Shared");
    fs::create_directories(engine / "assets/shared");
    std::ofstream(project / "Assets/Shared/Tex.png") << "project";
    std::ofstream(engine / "assets/shared/tex.png") << "engine";
    WritePngSignature(project / "Assets/Models/Plant/Textures/leaves_n.png");
    std::ofstream(project / "Assets/Models/Plant/plant.obj.oloimport") << "FlipUV: false\n";
    std::ofstream(project / "Assets/Models/Rock/rock.gltf")
        << R"({"buffers":[{"uri":"rock%20data.bin"},{"uri":"data:application/octet-stream;base64,AAAA"}],)"
        << R"("images":[{"uri":"rock_albedo.png"}]})";
    std::ofstream(project / "Assets/Models/Rock/rock data.bin") << "bytes";
    WritePngSignature(project / "Assets/Models/Rock/rock_albedo.png");
    // Third-party terms beside the data travel with it (#1732); a notice in a
    // folder nothing references stays home.
    std::ofstream(project / "Assets/Models/Rock/LICENSE.txt") << "CC-BY 4.0, credit the author";
    // A binary glTF keeps its mesh inside the file but may still name its
    // images outside it: every kit model under Models/KenneyVehicles does.
    fs::create_directories(project / "Assets/Models/Kit/Textures");
    WriteGlb(project / "Assets/Models/Kit/ship.glb",
             R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":4}],"images":[{"uri":"Textures/colormap.png"}]})");
    WritePngSignature(project / "Assets/Models/Kit/Textures/colormap.png");
    // Not a glTF at all, whatever it is called: named by a scene, staged, and
    // read for nothing.
    std::ofstream(project / "Assets/Models/Kit/broken.glb", std::ios::binary) << "glTF";
    std::ofstream(project / "Assets/Models/Unused/unused.obj") << "v 0 0 0\n";
    std::ofstream(project / "Assets/Models/Unused/NOTICE.txt") << "unused";
    fs::create_directories(project / "Assets/Audio");
    std::ofstream(project / "Assets/Audio/Wind.ogg") << "ogg";
    WritePngSignature(project / "Assets/Skies/Day/right.png");
    WritePngSignature(project / "Assets/Skies/Day/left.png");
    WritePngSignature(engine / "assets/textures/leaf_normal.png");

    const fs::path scene = project / "Assets/Scenes/Meadow.olo";
    std::ofstream(scene) << "Scene: Meadow.olo\n"
                            "Entities:\n"
                            "  - Entity: 1\n"
                            "    TagComponent:\n"
                            "      Tag: Assets is not a path\n"
                            "    FoliageComponent:\n"
                            "      Layers:\n"
                            "        - Name: Grass\n"
                            "          MeshPath: Assets/Models/Plant/plant.obj\n"
                            "          NormalMapPath: assets/textures/leaf_normal.png\n"
                            "          RoughnessMapPath: assets/textures/missing.png\n"
                            "        - Name: Rocks\n"
                            "          MeshPath: Assets/Models/Rock/rock.gltf\n"
                            "          AlbedoPath: ../outside/texture.png\n"
                            "          ThicknessMapPath: Assets/../../escape.png\n"
                            "    EnvironmentMapComponent:\n"
                            "      FilePath: Assets/Skies/Day\n"
                            "  - Entity: 2\n"
                            "    AudioSourceComponent:\n"
                            "      Filepath: Audio/Wind.ogg\n"
                            "  - Entity: 3\n"
                            "    FoliageComponent:\n"
                            "      Layers:\n"
                            "        - AlbedoPath: ../outside/texture.png\n"
                            "    MaterialComponent:\n"
                            "      AlbedoMapPath: Resources/Icons/marker.png\n"
                            "  - Entity: 5\n"
                            "    ModelComponent:\n"
                            "      FilePath: Assets/Models/Kit/ship.glb\n"
                            "  - Entity: 6\n"
                            "    ModelComponent:\n"
                            "      FilePath: Assets/Models/Kit/broken.glb\n"
                            "  - Entity: 4\n"
                            "    MaterialA: Assets/Shared/Tex.png\n"
                            "    MaterialB: assets/shared/tex.png\n"
                            "    LooseModel: tree.obj\n";
    fs::create_directories(project.parent_path() / "outside");
    WritePngSignature(project.parent_path() / "outside/texture.png");

    sizet copiedCount = 0;
    std::vector<std::string> unresolved;
    std::string errorMessage;
    ASSERT_TRUE(StageSceneReferencedContent({ scene }, project, "Assets", engine, output, copiedCount, unresolved,
                                            errorMessage))
        << errorMessage;

    const std::array staged{
        fs::path{ "Assets/Models/Plant/plant.obj" },
        fs::path{ "Assets/Models/Plant/plant.mtl" },
        fs::path{ "Assets/Models/Plant/bark.mtl" },                // the second name on the mtllib line
        fs::path{ "Assets/Models/Plant/Textures/chrome.png" },     // after "-type sphere -mm 0 1"
        fs::path{ "Assets/Models/Plant/Textures/leaves big.png" }, // after "-s 1 1 1", spaces and all
        fs::path{ "Assets/Models/Plant/Textures/leaves_n.png" },
        fs::path{ "Assets/Models/Plant/plant.obj.oloimport" },
        fs::path{ "Assets/Models/Rock/rock.gltf" },
        fs::path{ "Assets/Models/Rock/rock data.bin" },
        fs::path{ "Assets/Models/Rock/rock_albedo.png" },
        fs::path{ "Assets/Models/Rock/LICENSE.txt" }, // the licence beside a staged model
        fs::path{ "Assets/Models/Kit/ship.glb" },
        fs::path{ "Assets/Models/Kit/Textures/colormap.png" }, // named in the .glb's JSON chunk
        fs::path{ "Assets/Models/Kit/broken.glb" },
        fs::path{ "Assets/Skies/Day/left.png" },
        fs::path{ "Assets/Skies/Day/right.png" },
        fs::path{ "assets/textures/leaf_normal.png" },
        // Asset-relative: an audio source's Filepath is read back as
        // <AssetDirectory>/<value>.
        fs::path{ "Assets/Audio/Wind.ogg" },
        fs::path{ "Resources/Icons/marker.png" },
        fs::path{ "tree.obj" },
        fs::path{ "tree.mtl" },
    };
    for (const auto& path : staged)
    {
        EXPECT_TRUE(fs::is_regular_file(output / path)) << path.generic_string() << " was not staged";
    }
    // ...plus exactly one of the two colliding files.
    EXPECT_EQ(copiedCount, staged.size() + 1u);
    EXPECT_TRUE(fs::is_regular_file(output / "Assets/Shared/Tex.png"));
    EXPECT_FALSE(fs::exists(output / "Assets/Models/Unused/unused.obj")) << "an unreferenced model was staged";
    EXPECT_FALSE(fs::exists(output / "Assets/Models/Unused/NOTICE.txt")) << "a notice with no staged data was staged";
    EXPECT_FALSE(fs::exists(output / "Assets/Scenes")) << "the scenes ship through CopySceneFiles, not here";

    // Missing, outside the project, escaping the asset root, and colliding:
    // each named once (the ../ reference appears twice), none a build failure.
    ASSERT_EQ(unresolved.size(), 4u);
    const auto mentions = [&](const std::string& needle)
    {
        return std::ranges::any_of(unresolved, [&](const std::string& line)
                                   { return line.find(needle) != std::string::npos; });
    };
    EXPECT_TRUE(mentions("assets/textures/missing.png"));
    EXPECT_TRUE(mentions("../outside/texture.png"));
    EXPECT_TRUE(mentions("escape.png"));
    EXPECT_TRUE(mentions("collides with"));
    for (const auto& line : unresolved)
    {
        EXPECT_EQ(line.rfind("Meadow.olo: ", 0), 0u) << "an unresolved reference must name its scene: " << line;
    }
}

// A game module's own content (GameModuleRegistry::AddPackagedContent), which no
// scene names, ships like a scene reference: the glTF with its buffer and its
// folder's notice. A path that names no file is reported, not skipped (#1863:
// two of the three guest skier bodies were missing from a packaged game).
TEST(GameBuildPipelineTest, ModuleContentStagesWithItsDependencies)
{
    namespace fs = std::filesystem;
    const auto project = OloEngine::Tests::TempDir("module-content-project");
    const auto engine = OloEngine::Tests::TempDir("module-content-engine");
    const auto output = OloEngine::Tests::TempDir("module-content-out");
    fs::create_directories(project / "Assets/Scenes");
    fs::create_directories(project / "Assets/Models/Skier");
    std::ofstream(project / "Assets/Models/Skier/Body.gltf")
        << R"({"asset":{"version":"2.0"},"buffers":[{"uri":"Body.bin","byteLength":4}]})";
    std::ofstream(project / "Assets/Models/Skier/Body.bin") << "abcd";
    std::ofstream(project / "Assets/Models/Skier/LICENSE.txt") << "the body's terms";
    const fs::path scene = project / "Assets/Scenes/Empty.olo";
    std::ofstream(scene) << "Scene: Empty.olo\nEntities: []\n";

    const std::vector<std::string> moduleContent{ "Models/Skier/Body.gltf", "Models/Skier/Missing.gltf" };
    sizet copiedCount = 0;
    std::vector<std::string> unresolved;
    std::string errorMessage;
    ASSERT_TRUE(StageSceneReferencedContent({ scene }, project, "Assets", engine, output, copiedCount, unresolved, errorMessage,
                                            moduleContent))
        << errorMessage;
    EXPECT_TRUE(fs::exists(output / "Assets/Models/Skier/Body.gltf"));
    EXPECT_TRUE(fs::exists(output / "Assets/Models/Skier/Body.bin")) << "the buffer the glTF opens";
    EXPECT_TRUE(fs::exists(output / "Assets/Models/Skier/LICENSE.txt")) << "the folder's notice";
    ASSERT_EQ(unresolved.size(), 1u);
    EXPECT_NE(unresolved[0].find("Missing.gltf"), std::string::npos) << unresolved[0];

    // Control: without the module's list, nothing of the body ships.
    const auto bare = OloEngine::Tests::TempDir("module-content-bare");
    unresolved.clear();
    ASSERT_TRUE(StageSceneReferencedContent({ scene }, project, "Assets", engine, bare, copiedCount, unresolved, errorMessage))
        << errorMessage;
    EXPECT_FALSE(fs::exists(bare / "Assets/Models/Skier/Body.gltf"));
}

// A JSON file the module opens names what it opens next (KESTREL's movement sets: a list
// of files, each with its bodies), so adding a body to one ships it without a new build.
TEST(GameBuildPipelineTest, ModuleContentFollowsItsJsonFiles)
{
    namespace fs = std::filesystem;
    const auto project = OloEngine::Tests::TempDir("module-json-project");
    const auto engine = OloEngine::Tests::TempDir("module-json-engine");
    const auto output = OloEngine::Tests::TempDir("module-json-out");
    fs::create_directories(project / "Assets/Scenes");
    fs::create_directories(project / "Assets/Models/Board");
    std::ofstream(project / "Assets/Models/Sets.json") << R"({"sets": ["Models/Board/Set.json", "Models/Sets.json"]})";
    std::ofstream(project / "Assets/Models/Board/Set.json")
        << R"({"name": "Board", "share": 0.5, "bodies": [{"name": "Rider", "model": "Models/Board/Rider.gltf"}]})";
    std::ofstream(project / "Assets/Models/Board/Rider.gltf")
        << R"({"asset":{"version":"2.0"},"buffers":[{"uri":"Rider.bin","byteLength":4}]})";
    std::ofstream(project / "Assets/Models/Board/Rider.bin") << "abcd";
    std::ofstream(project / "Assets/Models/Board/Other.gltf") << R"({"asset":{"version":"2.0"}})";
    const fs::path scene = project / "Assets/Scenes/Empty.olo";
    std::ofstream(scene) << "Scene: Empty.olo\nEntities: []\n";

    const std::vector<std::string> moduleContent{ "Models/Sets.json" };
    sizet copiedCount = 0;
    std::vector<std::string> unresolved;
    std::string errorMessage;
    ASSERT_TRUE(StageSceneReferencedContent({ scene }, project, "Assets", engine, output, copiedCount, unresolved, errorMessage,
                                            moduleContent))
        << errorMessage;
    for (const char* file : { "Models/Sets.json", "Models/Board/Set.json", "Models/Board/Rider.gltf", "Models/Board/Rider.bin" })
        EXPECT_TRUE(fs::exists(output / "Assets" / file)) << file;
    EXPECT_FALSE(fs::exists(output / "Assets/Models/Board/Other.gltf")) << "control: only what is named";
    EXPECT_TRUE(unresolved.empty()) << (unresolved.empty() ? std::string{} : unresolved[0]);

    // What one of them names and nobody has is reported, at every depth.
    std::ofstream(project / "Assets/Models/Sets.json") << R"({"sets": ["Models/Board/Set.json", "Models/Sled/Set.json"]})";
    std::ofstream(project / "Assets/Models/Board/Set.json") << R"({"name": "Board and/or skis", "bodies": [{"model": "Models/Board/Gone.gltf"}]})";
    const auto broken = OloEngine::Tests::TempDir("module-json-broken");
    unresolved.clear();
    ASSERT_TRUE(StageSceneReferencedContent({ scene }, project, "Assets", engine, broken, copiedCount, unresolved, errorMessage,
                                            moduleContent))
        << errorMessage;
    ASSERT_EQ(unresolved.size(), 2u);
    for (const char* gone : { "Models/Sled/Set.json", "Models/Board/Gone.gltf" })
        EXPECT_TRUE(std::ranges::any_of(unresolved, [&](const std::string& line)
                                        { return line.find(gone) != std::string::npos; }))
            << gone;
}

// The same for YAML (KESTREL's sound beds): a clip replaced in the file ships without a new build,
// and the one it replaced does not.
TEST(GameBuildPipelineTest, ModuleContentFollowsItsYamlFiles)
{
    namespace fs = std::filesystem;
    const auto project = OloEngine::Tests::TempDir("module-yaml-project");
    const auto engine = OloEngine::Tests::TempDir("module-yaml-engine");
    const auto output = OloEngine::Tests::TempDir("module-yaml-out");
    fs::create_directories(project / "Assets/Scenes");
    fs::create_directories(project / "Assets/Audio/Beds");
    std::ofstream(project / "Assets/Audio/Sound.yaml")
        << "Beds:\n  - {Name: Wind, Clip: Audio/Beds/WindRecorded.wav, GainDb: -4}\n  - {Name: Rain, Clip: Audio/Beds/Gone.wav}\n";
    std::ofstream(project / "Assets/Audio/Beds/WindRecorded.wav") << "recorded";
    std::ofstream(project / "Assets/Audio/Beds/Wind.wav") << "generated";
    const fs::path scene = project / "Assets/Scenes/Empty.olo";
    std::ofstream(scene) << "Scene: Empty.olo\nEntities: []\n";

    const std::vector<std::string> moduleContent{ "Audio/Sound.yaml" };
    sizet copiedCount = 0;
    std::vector<std::string> unresolved;
    std::string errorMessage;
    ASSERT_TRUE(StageSceneReferencedContent({ scene }, project, "Assets", engine, output, copiedCount, unresolved, errorMessage,
                                            moduleContent))
        << errorMessage;
    EXPECT_TRUE(fs::exists(output / "Assets/Audio/Sound.yaml"));
    EXPECT_TRUE(fs::exists(output / "Assets/Audio/Beds/WindRecorded.wav"));
    EXPECT_FALSE(fs::exists(output / "Assets/Audio/Beds/Wind.wav")) << "control: only what is named";
    ASSERT_EQ(unresolved.size(), 1u);
    EXPECT_NE(unresolved[0].find("Audio/Beds/Gone.wav"), std::string::npos) << unresolved[0];
}

// A module names its content explicitly, so a path with no slash or dot (an
// extensionless file at the asset root) still ships: the scene-text heuristic
// is for scene scalars, not for the module's list.
TEST(GameBuildPipelineTest, ModuleContentWithoutSlashOrDotStages)
{
    namespace fs = std::filesystem;
    const auto project = OloEngine::Tests::TempDir("module-content-bare-name-project");
    const auto engine = OloEngine::Tests::TempDir("module-content-bare-name-engine");
    const auto output = OloEngine::Tests::TempDir("module-content-bare-name-out");
    fs::create_directories(project / "Assets/Scenes");
    std::ofstream(project / "Assets/GuestData") << "guests";
    const fs::path scene = project / "Assets/Scenes/Empty.olo";
    std::ofstream(scene) << "Scene: Empty.olo\nEntities: []\n";

    // "Assets/GuestData" is the control: the asset-directory spelling already ships.
    for (const std::string value : { "GuestData", "Assets/GuestData" })
    {
        const auto out = output / (value == "GuestData" ? "bare" : "rooted");
        const std::vector<std::string> moduleContent{ value };
        sizet copiedCount = 0;
        std::vector<std::string> unresolved;
        std::string errorMessage;
        ASSERT_TRUE(StageSceneReferencedContent({ scene }, project, "Assets", engine, out, copiedCount, unresolved, errorMessage,
                                                moduleContent))
            << errorMessage;
        EXPECT_TRUE(fs::exists(out / "Assets/GuestData")) << value;
        EXPECT_TRUE(unresolved.empty()) << value << ": " << (unresolved.empty() ? std::string{} : unresolved[0]);
    }

    // A scene scalar spelled the same is ordinary text, not a path.
    const fs::path textScene = project / "Assets/Scenes/Text.olo";
    std::ofstream(textScene) << "Scene: Text.olo\nEntities:\n  - Tag: GuestData\n";
    const auto textOut = output / "text";
    sizet copiedCount = 0;
    std::vector<std::string> unresolved;
    std::string errorMessage;
    ASSERT_TRUE(StageSceneReferencedContent({ textScene }, project, "Assets", engine, textOut, copiedCount, unresolved, errorMessage))
        << errorMessage;
    EXPECT_FALSE(fs::exists(textOut / "Assets/GuestData")) << "a scene's plain words are not taken for files";
}

TEST(GameBuildPipelineTest, ShaderPackIsStagedWhenPresent)
{
    const auto editorAssets = OloEngine::Tests::TempDir("shaderpack-src");
    const auto outputAssets = OloEngine::Tests::TempDir("shaderpack-dst");
    std::filesystem::create_directories(editorAssets);

    const auto packSrc = editorAssets / "ShaderPack.osp";
    std::ofstream(packSrc) << "not a real pack, just bytes for the copy step";

    bool packStaged = false;
    std::string errorMessage;
    ASSERT_TRUE(StageShaderPack(packSrc, outputAssets, packStaged, errorMessage)) << errorMessage;

    EXPECT_TRUE(packStaged);
    EXPECT_TRUE(std::filesystem::exists(outputAssets / "ShaderPack.osp"));
}

TEST(GameBuildPipelineTest, ShaderPackStagingIsANoOpWhenAbsent)
{
    const auto editorAssets = OloEngine::Tests::TempDir("shaderpack-src-missing");
    const auto outputAssets = OloEngine::Tests::TempDir("shaderpack-dst-missing");
    std::filesystem::create_directories(editorAssets);
    // Deliberately no ShaderPack.osp written — a fresh worktree, or the CI
    // bake step never ran, is not a build failure (issue #908's plan
    // explicitly leans "explicit on request" for whether it exists).

    bool packStaged = false;
    std::string errorMessage;
    ASSERT_TRUE(StageShaderPack(editorAssets / "ShaderPack.osp", outputAssets, packStaged, errorMessage))
        << errorMessage;

    EXPECT_FALSE(packStaged);
    EXPECT_FALSE(std::filesystem::exists(outputAssets / "ShaderPack.osp"));
}

TEST(GameBuildPipelineTest, ToStringIsHumanReadable)
{
    EXPECT_STREQ(ToString(BuildTargetPlatform::Windows), "Windows");
    EXPECT_STREQ(ToString(BuildTargetPlatform::Linux), "Linux");
}

// The core "fail loudly" contract (#891 acceptance criterion 4). This check
// runs before ValidateProject, so it needs no active project — an unsupported
// target must be rejected on its own, without an output directory ever being
// created for it.
TEST(GameBuildPipelineTest, BuildRejectsATargetThisHostCannotProduce)
{
    const auto unsupportedPlatform = NonHostPlatform();

    GameBuildSettings settings;
    settings.GameName = "UnsupportedTargetTestGame";
    settings.TargetPlatform = unsupportedPlatform;
    settings.OutputDirectory = OloEngine::Tests::TempDir("unsupported-target-build");

    std::atomic<f32> progress{ 0.0f };
    GameBuildResult result = GameBuildPipeline::Build(settings, progress);

    EXPECT_FALSE(result.Success);
    EXPECT_NE(result.ErrorMessage.find(ToString(unsupportedPlatform)), std::string::npos)
        << "the error should name the platform that was rejected: " << result.ErrorMessage;
    EXPECT_NE(result.ErrorMessage.find("cross-compilation"), std::string::npos)
        << "the error should explain WHY, not just fail silently opaque: " << result.ErrorMessage;

    // No output should have been produced for a build that never got past
    // the platform gate — the whole point is to avoid a folder that looks
    // fine and doesn't run. Check the filesystem directly, not just the
    // returned struct: the gate must reject before EVER creating the
    // <OutputDirectory>/<GameName> staging directory.
    EXPECT_TRUE(result.OutputPath.empty());
    EXPECT_FALSE(std::filesystem::exists(settings.OutputDirectory / settings.GameName))
        << "the platform gate must reject before creating any output directory.";
}

TEST(GameBuildPipelineTest, BuildAcceptsTheHostPlatformPastTheGate)
{
    // A supported target must clear the platform gate — the very next check
    // (no active project) is what should fail it instead, proving the gate
    // itself doesn't reject a legitimate build.
    GameBuildSettings settings;
    settings.GameName = "SupportedTargetTestGame";
    settings.TargetPlatform = GetHostBuildPlatform();
    // The gate is passed, so the pipeline creates <OutputDirectory>/<GameName> before the
    // no-project check fails it. Without an explicit OutputDirectory that lands in the
    // working directory (OloEditor/ under ctest) and stays there as untracked junk.
    settings.OutputDirectory = OloEngine::Tests::TempDir("supported-target-build");

    std::atomic<f32> progress{ 0.0f };
    GameBuildResult result = GameBuildPipeline::Build(settings, progress);

    EXPECT_FALSE(result.Success);
    EXPECT_EQ(result.ErrorMessage.find("cross-compilation"), std::string::npos)
        << "a supported target must not be rejected by the platform gate: " << result.ErrorMessage;
}
