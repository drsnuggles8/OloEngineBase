// OLO_TEST_LAYER: unit

// No text the player can meet says "sandbox" or "lab" (#2208): there is one New game, and the
// words are ours, not the player's. Reads the string literals of the game's C++ and C# sources,
// its content and scenes, and the guide in the package. Comments, test code and the names of
// fixtures may use the words.

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        [[nodiscard]] std::string ReadText(const std::filesystem::path& file)
        {
            std::ifstream stream(file, std::ios::binary);
            EXPECT_TRUE(stream) << file.string();
            return { std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>() };
        }

        // Whether `text` has one of the words, whatever its case, and not as part of another
        // ("label", "available").
        [[nodiscard]] bool SaysIt(const std::string_view text)
        {
            const auto lower = [](const char c)
            { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); };
            const auto isLetter = [&](const sizet at)
            { return at < text.size() && std::isalpha(static_cast<unsigned char>(text[at])) != 0; };
            for (const std::string_view word : { "sandbox", "lab" })
            {
                for (sizet at = 0; at + word.size() <= text.size(); ++at)
                {
                    const bool same = std::ranges::equal(text.substr(at, word.size()), word, {}, lower);
                    if (same && (at == 0 || !isLetter(at - 1)) && !isLetter(at + word.size()))
                        return true;
                }
            }
            return false;
        }

        // The string literals of a C++ or C# source, without its comments. An escaped quote stays in
        // its literal; a character literal is not text.
        [[nodiscard]] std::vector<std::string> Literals(const std::string_view source)
        {
            std::vector<std::string> literals;
            for (sizet at = 0; at < source.size(); ++at)
            {
                const std::string_view rest = source.substr(at);
                if (rest.starts_with("//"))
                {
                    at = std::min(source.find('\n', at), source.size());
                }
                else if (rest.starts_with("/*"))
                {
                    const auto end = source.find("*/", at + 2);
                    at = end == std::string_view::npos ? source.size() : end + 1;
                }
                else if (rest.front() == '"' || rest.front() == '\'')
                {
                    const char quote = rest.front();
                    std::string text;
                    for (++at; at < source.size() && source[at] != quote && source[at] != '\n'; ++at)
                    {
                        if (source[at] == '\\')
                            text += source[at++];
                        if (at < source.size())
                            text += source[at];
                    }
                    if (quote == '"')
                        literals.push_back(std::move(text));
                }
                // A digit separator is not the start of a character literal.
                else if (std::isdigit(static_cast<unsigned char>(rest.front())) && rest.size() > 1 && rest[1] == '\'')
                {
                    ++at;
                }
            }
            return literals;
        }

        [[nodiscard]] std::vector<std::filesystem::path> FilesBelow(const std::filesystem::path& folder, const std::vector<std::string_view>& extensions)
        {
            std::vector<std::filesystem::path> files;
            for (const auto& entry : std::filesystem::recursive_directory_iterator(folder))
            {
                const std::string extension = entry.path().extension().string();
                if (entry.is_regular_file() && std::ranges::find(extensions, extension) != extensions.end())
                    files.push_back(entry.path());
            }
            std::ranges::sort(files);
            return files;
        }
    } // namespace

    TEST(KestrelPlayerText, TheScannerReadsTextAndOnlyText)
    {
        const auto literals = Literals("// \"sandbox\"\nui.Button(\"New \\\"sandbox\\\"\"); /* \"lab\" */ x = 1'000; y = '\"'; z(\"Label\");");
        const std::vector<std::string> expected{ "New \\\"sandbox\\\"", "Label" };
        EXPECT_EQ(literals, expected);
        EXPECT_TRUE(SaysIt("New Sandbox"));
        EXPECT_TRUE(SaysIt("quicksave_lab-4"));
        EXPECT_FALSE(SaysIt("Label, available, laboratory"));
    }

    TEST(KestrelPlayerText, NothingThePlayerReadsSaysSandboxOrLab)
    {
        // The two IDs and the two names before #2208, which are read so that old saves load.
        constexpr sizet kOldNames = 4;
        sizet oldNames = 0;
        sizet read = 0;
        auto sources = FilesBelow(ProjectDirectory() / "Source" / "Kestrel", { ".cpp", ".h" });
        std::ranges::move(FilesBelow(ProjectDirectory() / "Assets" / "Scripts" / "Source", { ".cs" }), std::back_inserter(sources));
        for (const auto& file : sources)
        {
            const std::string name = file.filename().string();
            // Test code that ships in the script assembly; its texts go to the test's log.
            if (name.ends_with("Checks.cs"))
                continue;
            for (const auto& literal : Literals(ReadText(file)))
            {
                ++read;
                if (!SaysIt(literal))
                    continue;
                if (name == "ResortSaves.cpp")
                    ++oldNames;
                else
                    ADD_FAILURE() << file.string() << ": \"" << literal << '"';
            }
        }
        EXPECT_GT(read, 3000u) << "the sources were not read";
        EXPECT_EQ(oldNames, kOldNames) << "ResortSaves.cpp has another text with the words, or no longer reads the old names";

        auto assets = FilesBelow(ProjectDirectory() / "Assets" / "Content", { ".olocontent" });
        std::ranges::move(FilesBelow(ProjectDirectory() / "Assets" / "Scenes", { ".olo" }), std::back_inserter(assets));
        EXPECT_GE(assets.size(), 8u);
        for (const auto& file : assets)
            EXPECT_FALSE(SaysIt(ReadText(file))) << file.string();

        // The guide a tester gets: README.txt in the package.
        const std::string package = ReadText(RepositoryRoot() / "scripts" / "steam" / "KestrelPackage.psm1");
        const auto begin = package.find("function Get-KestrelPlaytestReadme");
        ASSERT_NE(begin, std::string::npos);
        const auto end = package.find("\n\"@", begin);
        ASSERT_NE(end, std::string::npos);
        const std::string guide = package.substr(begin, end - begin);
        EXPECT_NE(guide.find("New game"), std::string::npos);
        EXPECT_FALSE(SaysIt(guide));
    }
} // namespace Kestrel::Tests
