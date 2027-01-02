// Content definitions (issue #1843): the generic loader, validator and fingerprint
// a game's data files go through. The schemas here are the test's own; KESTREL's
// real schemas and data are tested in Kestrel-Tests.
//
// OLO_TEST_LAYER: unit

#include "OloEnginePCH.h"
#include <gtest/gtest.h>
#include "TestTempDir.h"

#include "OloEngine/Asset/AssetPackBuilder.h"
#include "OloEngine/Asset/AssetRegistry.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Asset/AssetManager/RuntimeAssetManager.h"
#include "OloEngine/Content/ContentDatabase.h"
#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Content/ContentDefinitionsAsset.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameManager.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/FileStream.h"

#include <algorithm>
#include <cctype>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

using namespace OloEngine;

namespace
{
    constexpr std::string_view kScheme = "testgame-content";

    // A Gadget exercises every field kind; a Tech has prerequisites that must not
    // loop. Name and Color are presentation-only.
    std::vector<ContentTypeSchema> TestSchemas()
    {
        ContentTypeSchema gadget;
        gadget.Type = "Gadget";
        gadget.Version = 2;
        gadget.IdPrefix = "testgame.gadget.";
        gadget.Fields.Add(ContentFieldSchema::String("Name").Presentation());
        gadget.Fields.Add(ContentFieldSchema::Integer("Cost").Range(i64{ 0 }, i64{ 1'000'000 }));
        gadget.Fields.Add(ContentFieldSchema::Number("Weight").Range(0.0, 100.0).Optional(ContentValue::MakeNumber(1.5)));
        gadget.Fields.Add(ContentFieldSchema::Vec3("Size").Range(0.01, 500.0));
        gadget.Fields.Add(ContentFieldSchema::Vec4("Color").Range(0.0, 1.0).Presentation().Optional(ContentValue::MakeVec4(1, 1, 1, 1)));
        gadget.Fields.Add(ContentFieldSchema::Enum("Category", { "Small", "Large" }));
        gadget.Fields.Add(ContentFieldSchema::Bool("Indoor").Optional(ContentValue::MakeBool(false)));
        gadget.Fields.Add(ContentFieldSchema::ReferenceList("RequiresTech", "Tech").Optional(ContentValue::MakeReferenceList()));

        ContentTypeSchema tech;
        tech.Type = "Tech";
        tech.Version = 1;
        tech.IdPrefix = "testgame.tech.";
        tech.Fields.Add(ContentFieldSchema::Integer("Year").Range(i64{ 1900 }, i64{ 2100 }));
        tech.Fields.Add(ContentFieldSchema::ReferenceList("Prerequisites", "Tech").Acyclic().Optional(ContentValue::MakeReferenceList()));
        tech.Fields.Add(ContentFieldSchema::Reference("Successor", "Tech").Optional(ContentValue::MakeReference("testgame.tech.none")));
        return { gadget, tech };
    }

    // Successor's default names a definition every content set here carries.
    constexpr std::string_view kTechNone = R"(
  - Type: Tech
    Id: testgame.tech.none
    SchemaVersion: 1
    Year: 1900
    Successor: testgame.tech.none
)";

    constexpr std::string_view kGadgets = R"(
  - Type: Gadget
    Id: testgame.gadget.lamp
    SchemaVersion: 2
    Name: Lamp
    Cost: 450
    Size: [1, 2.5, 1]
    Category: Small
    RequiresTech: [testgame.tech.electric]
  - Type: Gadget
    Id: testgame.gadget.crane
    SchemaVersion: 2
    Name: Crane
    Cost: 90000
    Weight: 80
    Size: [4, 30, 4]
    Color: [0.9, 0.7, 0.1, 1]
    Category: Large
    Indoor: false
)";

    constexpr std::string_view kTechs = R"(
  - Type: Tech
    Id: testgame.tech.steam
    SchemaVersion: 1
    Year: 1910
  - Type: Tech
    Id: testgame.tech.electric
    SchemaVersion: 1
    Year: 1925
    Prerequisites: [testgame.tech.steam]
)";

    std::string File(std::string_view body)
    {
        return std::string("Definitions:") + std::string(body);
    }

    ContentSource Source(std::string_view path, std::string_view text)
    {
        return { FString(path), FString(text) };
    }

    // The reference content in one file: four definitions of interest plus the
    // shared default target.
    std::vector<ContentSource> OneFile()
    {
        return { Source("Content/All.olocontent", File(std::string(kGadgets) + std::string(kTechs) + std::string(kTechNone))) };
    }

    ContentDatabase::BuildResult Build(const std::vector<ContentSource>& sources)
    {
        const auto schemas = TestSchemas();
        return ContentDatabase::Build(kScheme, schemas, sources);
    }

    std::string FirstError(const ContentDatabase::BuildResult& result)
    {
        return result.Errors.IsEmpty() ? std::string() : result.Errors[0].Format();
    }

    u64 FingerprintOf(const std::vector<ContentSource>& sources)
    {
        const auto result = Build(sources);
        EXPECT_TRUE(result.Succeeded()) << FirstError(result);
        return result.Succeeded() ? result.Database->GetFingerprint().Value : 0;
    }

    // The reference content with `from` replaced by `to` once.
    std::vector<ContentSource> Edited(std::string_view from, std::string_view to)
    {
        std::string text = OneFile()[0].Text.ToStdString();
        const auto at = text.find(from);
        EXPECT_NE(at, std::string::npos) << from;
        if (at != std::string::npos)
            text.replace(at, from.size(), to);
        return { Source("Content/All.olocontent", text) };
    }

    // Builds and expects exactly one error at that file, definition and field,
    // whose message contains `phrase`.
    void ExpectOneError(const std::vector<ContentSource>& sources, std::string_view file, std::string_view id,
                        std::string_view field, std::string_view phrase)
    {
        const auto result = Build(sources);
        ASSERT_FALSE(result.Succeeded()) << "content with a mistake must be refused as a whole";
        ASSERT_EQ(result.Errors.Num(), 1) << FirstError(result);
        const ContentError& error = result.Errors[0];
        EXPECT_EQ(error.File.ToView(), file) << error.Format();
        EXPECT_EQ(error.DefinitionId.ToView(), id) << error.Format();
        EXPECT_EQ(error.Field.ToView(), field) << error.Format();
        EXPECT_NE(error.Message.ToView().find(phrase), std::string_view::npos) << error.Format();
        EXPECT_GT(error.Line, 0) << error.Format();
    }

    void WriteText(const std::filesystem::path& path, std::string_view text)
    {
        std::ofstream file(path, std::ios::binary);
        file << text;
    }

    // Puts the open project and its asset manager back as they were on every exit
    // from a test that switches projects, an assertion's included, so no later test
    // inherits a temporary project or manager.
    struct ProjectStateGuard
    {
        Ref<Project> Active = Project::GetActive();
        Ref<AssetManagerBase> Assets = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
        ~ProjectStateGuard()
        {
            Project::RestoreActive(Active, Assets);
        }
    };

    void WriteProject(const std::filesystem::path& dir, std::string_view name)
    {
        WriteText(dir / "Test.oloproj", std::string("Project:\n  Name: ") + std::string(name) +
                                            "\n  StartScene: \"\"\n  AssetDirectory: \"Assets\"\n  ScriptModulePath: \"\"\n");
    }
} // namespace

// ── Loading ─────────────────────────────────────────────────────────────────

TEST(ContentDatabaseTest, LoadsEveryTypeWithStableIdsIndependentOfTheFileName)
{
    const std::string text = File(std::string(kGadgets) + std::string(kTechs) + std::string(kTechNone));
    const auto result = Build({ Source("Some/Arbitrary/Name.olocontent", text) });
    ASSERT_TRUE(result.Succeeded()) << FirstError(result);
    const ContentDatabase& db = *result.Database;

    EXPECT_EQ(db.GetAllDefinitions().size(), 5u);
    const auto gadgets = db.GetDefinitions("Gadget");
    ASSERT_EQ(gadgets.Num(), 2);
    EXPECT_EQ(gadgets[0]->Id.ToView(), "testgame.gadget.crane") << "by ID, not by file order";
    EXPECT_EQ(gadgets[1]->Id.ToView(), "testgame.gadget.lamp");
    EXPECT_EQ(db.GetDefinitions("Tech").Num(), 3);
    EXPECT_TRUE(db.GetDefinitions("Unknown").IsEmpty());

    const ContentDefinition* lamp = db.Find("testgame.gadget.lamp");
    ASSERT_NE(lamp, nullptr);
    constexpr auto lampRef = ContentRef::FromId("testgame.gadget.lamp");
    EXPECT_EQ(db.Find(lampRef), lamp);
    EXPECT_EQ(db.Find(ContentRef::FromId("testgame.gadget.missing")), nullptr);
    EXPECT_EQ(lamp->Type.ToView(), "Gadget");
    EXPECT_EQ(lamp->SchemaVersion, 2u);
    EXPECT_EQ(lamp->SourcePath.ToView(), "Some/Arbitrary/Name.olocontent");
    EXPECT_EQ(lamp->GetString("Name"), "Lamp");
    EXPECT_EQ(lamp->GetInteger("Cost"), 450);
    EXPECT_EQ(lamp->GetString("Category"), "Small");
    const auto size = lamp->GetVec3("Size");
    ASSERT_TRUE(size.has_value());
    EXPECT_DOUBLE_EQ(size->y, 2.5);
    ASSERT_EQ(lamp->GetReferences("RequiresTech").size(), 1u);
    EXPECT_EQ(lamp->GetReferences("RequiresTech")[0].ToView(), "testgame.tech.electric");
    EXPECT_FALSE(lamp->GetInteger("Name").has_value()) << "a typed read of another kind is empty";
    EXPECT_EQ(lamp->FindValue("NoSuchField"), nullptr);

    // The same definitions under another file name are the same definitions.
    const auto renamed = Build({ Source("Elsewhere.olocontent", text) });
    ASSERT_TRUE(renamed.Succeeded());
    ASSERT_NE(renamed.Database->Find(lampRef), nullptr);
    EXPECT_EQ(renamed.Database->Find(lampRef)->Id, lamp->Id);
    EXPECT_EQ(renamed.Database->GetFingerprint(), db.GetFingerprint());
}

TEST(ContentDatabaseTest, OmittedOptionalFieldsTakeTheirDefaults)
{
    const auto result = Build(OneFile());
    ASSERT_TRUE(result.Succeeded()) << FirstError(result);
    const ContentDefinition* lamp = result.Database->Find("testgame.gadget.lamp");
    ASSERT_NE(lamp, nullptr);
    const auto weight = lamp->GetNumber("Weight");
    ASSERT_TRUE(weight.has_value()) << "the default was not applied";
    EXPECT_DOUBLE_EQ(*weight, 1.5);
    EXPECT_EQ(lamp->GetBool("Indoor"), false);
    const auto color = lamp->GetVec4("Color");
    ASSERT_TRUE(color.has_value()) << "the default was not applied";
    EXPECT_DOUBLE_EQ(color->w, 1.0);
    const ContentDefinition* steam = result.Database->Find("testgame.tech.steam");
    ASSERT_NE(steam, nullptr);
    EXPECT_TRUE(steam->GetReferences("Prerequisites").empty());
    EXPECT_EQ(steam->GetString("Successor"), "testgame.tech.none");
}

// ── The validator: one test per kind of mistake, each naming file and field ─

TEST(ContentDatabaseTest, ScaledIntegersValidateInFileUnitsAndStoreDefaultsInEffectiveUnits)
{
    auto schemas = TestSchemas();
    schemas[0].Fields.Add(ContentFieldSchema::Integer("Fee").Range(i64{ -10 }, i64{ 10 }).ScaleIntegerBy(100).Optional(ContentValue::MakeInteger(-3)));
    const auto implicit = ContentDatabase::Build(kScheme, schemas, OneFile());
    ASSERT_TRUE(implicit.Succeeded()) << FirstError(implicit);
    const auto* lamp = implicit.Database->Find("testgame.gadget.lamp");
    ASSERT_NE(lamp, nullptr);
    EXPECT_EQ(lamp->GetInteger("Fee"), -300);

    const auto explicitDefault = ContentDatabase::Build(kScheme, schemas, Edited("Cost: 450", "Cost: 450\n    Fee: -3"));
    ASSERT_TRUE(explicitDefault.Succeeded()) << FirstError(explicitDefault);
    EXPECT_EQ(explicitDefault.Database->GetFingerprint(), implicit.Database->GetFingerprint());
    EXPECT_FALSE(ContentDatabase::Build(kScheme, schemas, Edited("Cost: 450", "Cost: 450\n    Fee: 11")).Succeeded());

    schemas[0].Fields.Add(ContentFieldSchema::Integer("Unbounded").ScaleIntegerBy(100));
    const auto invalid = ContentDatabase::Build(kScheme, schemas, OneFile());
    EXPECT_FALSE(invalid.Succeeded());
    EXPECT_NE(FirstError(invalid).find("bounds that fit after scaling"), std::string::npos);
}

TEST(ContentDatabaseTest, AValueOutsideItsRangeNamesTheFileAndField)
{
    ExpectOneError(Edited("Cost: 450", "Cost: -5"), "Content/All.olocontent", "testgame.gadget.lamp", "Cost", "outside the allowed range");
    ExpectOneError(Edited("Size: [1, 2.5, 1]", "Size: [1, 2.5, 0]"), "Content/All.olocontent", "testgame.gadget.lamp", "Size[2]",
                   "outside the allowed range");
}

TEST(ContentDatabaseTest, AMalformedValueNamesTheFileAndField)
{
    ExpectOneError(Edited("Cost: 450", "Cost: 450.5"), "Content/All.olocontent", "testgame.gadget.lamp", "Cost", "expected a whole number");
    ExpectOneError(Edited("Cost: 450", "Cost: lots"), "Content/All.olocontent", "testgame.gadget.lamp", "Cost", "expected a whole number");
    ExpectOneError(Edited("Size: [1, 2.5, 1]", "Size: [1, 2.5]"), "Content/All.olocontent", "testgame.gadget.lamp", "Size", "a list of 3 numbers");
    ExpectOneError(Edited("Size: [1, 2.5, 1]", "Size: [1, .nan, 1]"), "Content/All.olocontent", "testgame.gadget.lamp", "Size[1]", "finite number");
    ExpectOneError(Edited("Weight: 80", "Weight: .inf"), "Content/All.olocontent", "testgame.gadget.crane", "Weight", "finite number");
    ExpectOneError(Edited("Indoor: false", "Indoor: yes"), "Content/All.olocontent", "testgame.gadget.crane", "Indoor", "true or false");
    ExpectOneError(Edited("Category: Small", "Category: Medium"), "Content/All.olocontent", "testgame.gadget.lamp", "Category",
                   "not one of: Small, Large");
    ExpectOneError(Edited("Name: Lamp", "Name: \"\""), "Content/All.olocontent", "testgame.gadget.lamp", "Name", "is empty");
}

TEST(ContentDatabaseTest, AMissingRequiredFieldOrAnUnknownFieldIsRefused)
{
    ExpectOneError(Edited("    Cost: 450\n", ""), "Content/All.olocontent", "testgame.gadget.lamp", "Cost", "is missing");
    ExpectOneError(Edited("Cost: 450", "Cost: 450\n    Costt: 1"), "Content/All.olocontent", "testgame.gadget.lamp", "Costt", "not a field");
    ExpectOneError(Edited("Cost: 450", "Cost: 450\n    Cost: 451"), "Content/All.olocontent", "testgame.gadget.lamp", "Cost", "written twice");
}

TEST(ContentDatabaseTest, ABadIdTypeOrSchemaVersionIsRefused)
{
    ExpectOneError(Edited("Id: testgame.gadget.lamp", "Id: TestGame.Lamp"), "Content/All.olocontent", "Definitions[0]", "Id",
                   "not a valid content ID");
    ExpectOneError(Edited("Id: testgame.gadget.lamp", "Id: testgame.tech.lamp"), "Content/All.olocontent", "testgame.tech.lamp", "Id",
                   "must start with 'testgame.gadget.'");
    ExpectOneError(Edited("Type: Gadget\n    Id: testgame.gadget.lamp", "Type: Gizmo\n    Id: testgame.gadget.lamp"), "Content/All.olocontent",
                   "testgame.gadget.lamp", "Type", "not a definition type");
    ExpectOneError(Edited("Id: testgame.gadget.lamp\n    SchemaVersion: 2", "Id: testgame.gadget.lamp\n    SchemaVersion: 3"),
                   "Content/All.olocontent", "testgame.gadget.lamp", "SchemaVersion", "reads Gadget version 2");
}

TEST(ContentDatabaseTest, ADuplicateIdAcrossFilesNamesBothFiles)
{
    std::vector<ContentSource> sources = OneFile();
    sources.push_back(Source("Content/Copy.olocontent", File(R"(
  - Type: Tech
    Id: testgame.tech.steam
    SchemaVersion: 1
    Year: 1911
)")));
    ExpectOneError(sources, "Content/Copy.olocontent", "testgame.tech.steam", "Id", "already defined at Content/All.olocontent");

    // Reported against the same file whatever order the files come in.
    std::ranges::reverse(sources);
    ExpectOneError(sources, "Content/Copy.olocontent", "testgame.tech.steam", "Id", "already defined at Content/All.olocontent");
}

TEST(ContentDatabaseTest, ADanglingReferenceNamesTheFileAndField)
{
    ExpectOneError(Edited("RequiresTech: [testgame.tech.electric]", "RequiresTech: [testgame.tech.nuclear]"), "Content/All.olocontent",
                   "testgame.gadget.lamp", "RequiresTech", "references 'testgame.tech.nuclear', which no content file defines");
    ExpectOneError(Edited("RequiresTech: [testgame.tech.electric]", "RequiresTech: [testgame.gadget.crane]"), "Content/All.olocontent",
                   "testgame.gadget.lamp", "RequiresTech", "which is a Gadget, not a Tech");
    ExpectOneError(Edited("RequiresTech: [testgame.tech.electric]", "RequiresTech: [testgame.tech.electric, testgame.tech.electric]"),
                   "Content/All.olocontent", "testgame.gadget.lamp", "RequiresTech", "more than once");
    // A malformed ID is one mistake, reported once: not again as a dangling reference.
    ExpectOneError(Edited("RequiresTech: [testgame.tech.electric]", "RequiresTech: [TestGame.Tech.Electric]"), "Content/All.olocontent",
                   "testgame.gadget.lamp", "RequiresTech", "not a valid content ID");
}

TEST(ContentDatabaseTest, ACyclicReferenceNamesTheFileFieldAndTheWholeLoop)
{
    // steam -> electric -> steam, through Prerequisites (acyclic).
    const auto loop = Edited("    Id: testgame.tech.steam\n    SchemaVersion: 1\n    Year: 1910\n",
                             "    Id: testgame.tech.steam\n    SchemaVersion: 1\n    Year: 1910\n    Prerequisites: [testgame.tech.electric]\n");
    ExpectOneError(loop, "Content/All.olocontent", "testgame.tech.electric", "Prerequisites",
                   "dependency cycle: testgame.tech.electric -> testgame.tech.steam -> testgame.tech.electric");

    // A definition that is its own prerequisite.
    ExpectOneError(Edited("Prerequisites: [testgame.tech.steam]", "Prerequisites: [testgame.tech.electric]"), "Content/All.olocontent",
                   "testgame.tech.electric", "Prerequisites", "testgame.tech.electric -> testgame.tech.electric");

    // Successor is not marked acyclic, so testgame.tech.none naming itself is fine.
    EXPECT_TRUE(Build(OneFile()).Succeeded());
}

TEST(ContentDatabaseTest, AFileThatIsNotDefinitionsIsRefused)
{
    const auto broken = Build({ Source("Broken.olocontent", "Definitions: [unclosed") });
    ASSERT_EQ(broken.Errors.Num(), 1);
    EXPECT_EQ(broken.Errors[0].File.ToView(), "Broken.olocontent");
    EXPECT_NE(broken.Errors[0].Message.ToView().find("not valid YAML"), std::string_view::npos) << broken.Errors[0].Format();

    const auto wrongRoot = Build({ Source("List.olocontent", "- a\n- b\n") });
    ASSERT_FALSE(wrongRoot.Succeeded());
    EXPECT_NE(wrongRoot.Errors[0].Message.ToView().find("'Definitions' list"), std::string_view::npos) << wrongRoot.Errors[0].Format();

    // A second document after `---` is refused, not silently left out.
    const auto twoDocuments = Build(
        { Source("Two.olocontent", File(kTechNone) + "---\nDefinitions:\n  - {Type: Tech, Id: testgame.tech.hidden, SchemaVersion: 1, Year: 1}\n") });
    ASSERT_EQ(twoDocuments.Errors.Num(), 1) << FirstError(twoDocuments);
    EXPECT_NE(twoDocuments.Errors[0].Message.ToView().find("holds 2 YAML documents"), std::string_view::npos) << twoDocuments.Errors[0].Format();

    const auto extraKey = Build({ Source("Extra.olocontent", File(kTechNone) + "Other: 1\n") });
    ASSERT_FALSE(extraKey.Succeeded());
    EXPECT_EQ(extraKey.Errors[0].Field.ToView(), "Other") << extraKey.Errors[0].Format();
    EXPECT_NE(extraKey.Errors[0].Message.ToView().find("not a top-level key"), std::string_view::npos) << extraKey.Errors[0].Format();
}

TEST(ContentDatabaseTest, EveryMistakeIsReportedNotOnlyTheFirst)
{
    std::vector<ContentSource> sources = Edited("Cost: 450", "Cost: -1");
    std::string text = sources[0].Text.ToStdString();
    text.replace(text.find("Year: 1925"), 10, "Year: 1800");
    sources[0].Text = FString(text);
    const auto result = Build(sources);
    ASSERT_EQ(result.Errors.Num(), 2) << FirstError(result);
    EXPECT_EQ(result.Errors[0].Field.ToView(), "Cost") << "sorted by line";
    EXPECT_EQ(result.Errors[1].Field.ToView(), "Year");
    EXPECT_TRUE(result.Errors[0].Format().starts_with("Content/All.olocontent:6: testgame.gadget.lamp.Cost: ")) << result.Errors[0].Format();
}

TEST(ContentDatabaseTest, ASchemaMistakeIsReportedAgainstTheSchema)
{
    auto schemas = TestSchemas();
    schemas[0].Fields.Add(ContentFieldSchema::Reference("Part", "Widget"));
    schemas[1].Fields.Add(ContentFieldSchema::Integer("Rank").Range(i64{ 1 }, i64{ 5 }).Optional(ContentValue::MakeInteger(9)));
    const auto result = ContentDatabase::Build(kScheme, schemas, OneFile());
    ASSERT_EQ(result.Errors.Num(), 2) << FirstError(result);
    std::string all;
    for (const ContentError& error : result.Errors)
    {
        EXPECT_EQ(error.File.ToView(), "<schema>") << error.Format();
        all += error.Format() + "\n";
    }
    EXPECT_NE(all.find("references unknown type 'Widget'"), std::string::npos) << all;
    EXPECT_NE(all.find("field 'Rank': its default is 9, outside the allowed range"), std::string::npos) << all;

    // A range of the other kind would be stored and never checked.
    auto wrongRange = TestSchemas();
    wrongRange[1].Fields.Add(ContentFieldSchema::Integer("Era").Range(1900.0, 2100.0));
    wrongRange[1].Fields.Add(ContentFieldSchema::Number("Speed").Range(i64{ 0 }, i64{ 10 }));
    wrongRange[1].Fields.Add(ContentFieldSchema::String("Label").Range(0.0, 1.0));
    const auto ranged = ContentDatabase::Build(kScheme, wrongRange, OneFile());
    std::string rangeErrors;
    for (const ContentError& error : ranged.Errors)
        rangeErrors += error.Format() + "\n";
    EXPECT_EQ(ranged.Errors.Num(), 3) << rangeErrors;
    EXPECT_NE(rangeErrors.find("field 'Era': a number range on a Integer field is never checked; use Range(i64, i64)"), std::string::npos) << rangeErrors;
    EXPECT_NE(rangeErrors.find("field 'Speed': an integer range on a Number field is never checked"), std::string::npos) << rangeErrors;
    EXPECT_NE(rangeErrors.find("field 'Label': a number range on a String field"), std::string::npos) << rangeErrors;
}

// ── The fingerprint ─────────────────────────────────────────────────────────

TEST(ContentDatabaseTest, TheFingerprintIgnoresFileLayoutAndLoadOrder)
{
    const u64 reference = FingerprintOf(OneFile());

    // One definition type per file, in two different orders.
    std::vector<ContentSource> split = {
        Source("Gadgets.olocontent", File(kGadgets)),
        Source("Techs/Early.olocontent", File(kTechs)),
        Source("Techs/None.olocontent", File(kTechNone)),
    };
    EXPECT_EQ(FingerprintOf(split), reference);
    std::ranges::reverse(split);
    EXPECT_EQ(FingerprintOf(split), reference);

    // Keys reordered, comments, quoting, flow style, number spelling.
    const std::string rewritten = File(R"(
  # Techs first this time.
  - Type: Tech
    Year: 1925
    Prerequisites: ["testgame.tech.steam"]
    SchemaVersion: 1
    Id: testgame.tech.electric
  - {Type: Tech, Id: testgame.tech.steam, SchemaVersion: 1, Year: 1910}
  - Type: Gadget
    Category: Large
    Cost: 90000
    Id: testgame.gadget.crane
    SchemaVersion: 2
    Weight: 8.0e1
    Size: [4.0, 3e1, 4]
    Name: "Crane"
    Color: [0.9, 0.7, 0.1, 1.0]
  - Type: Gadget
    Id: testgame.gadget.lamp
    SchemaVersion: 2
    Name: Lamp
    Cost: 0450
    Size: [1, 2.50, 1]
    Category: Small
    RequiresTech: [testgame.tech.electric]
    Weight: 1.5
)") + std::string(kTechNone);
    EXPECT_EQ(FingerprintOf({ Source("Rewritten.olocontent", rewritten) }), reference);

    // A reference list is a set: the order it is written in carries no meaning.
    const auto twoRefs = [](std::string_view list)
    { return Edited("RequiresTech: [testgame.tech.electric]", list); };
    EXPECT_EQ(FingerprintOf(twoRefs("RequiresTech: [testgame.tech.electric, testgame.tech.steam]")),
              FingerprintOf(twoRefs("RequiresTech: [testgame.tech.steam, testgame.tech.electric]")));
}

TEST(ContentDatabaseTest, TheFingerprintCoversDefaultsTheSameAsWrittenValues)
{
    const u64 reference = FingerprintOf(OneFile());
    // The lamp's omitted Weight, Indoor and Color written out at their defaults.
    EXPECT_EQ(FingerprintOf(Edited("Category: Small", "Category: Small\n    Weight: 1.5\n    Indoor: false\n    Color: [1, 1, 1, 1]")), reference);
    // A written value that differs from the default changes the content.
    EXPECT_NE(FingerprintOf(Edited("Category: Small", "Category: Small\n    Weight: 1.25")), reference);
}

TEST(ContentDatabaseTest, EveryGameplayChangeChangesTheFingerprint)
{
    const u64 reference = FingerprintOf(OneFile());
    const std::vector<std::pair<std::string_view, std::string_view>> changes = {
        { "Cost: 450", "Cost: 451" },                                                        // Integer
        { "Weight: 80", "Weight: 80.000001" },                                               // Number
        { "Size: [1, 2.5, 1]", "Size: [1, 2.5, 1.5]" },                                      // Vec3
        { "Category: Small", "Category: Large" },                                            // Enum
        { "Indoor: false", "Indoor: true" },                                                 // Bool
        { "RequiresTech: [testgame.tech.electric]", "RequiresTech: [testgame.tech.steam]" }, // ReferenceList
        { "Year: 1925", "Year: 1926" },                                                      // a referenced definition
        { "Id: testgame.gadget.lamp", "Id: testgame.gadget.lantern" },                       // an ID
    };
    std::vector<u64> seen = { reference };
    for (const auto& [from, to] : changes)
    {
        SCOPED_TRACE(std::string(from) + " -> " + std::string(to));
        const u64 changed = FingerprintOf(Edited(from, to));
        EXPECT_EQ(std::ranges::find(seen, changed), seen.end()) << "a gameplay change must give a fingerprint no other content had";
        seen.push_back(changed);
    }

    // A new definition, another scheme, another schema version.
    std::vector<ContentSource> more = OneFile();
    more.push_back(Source("More.olocontent", File("\n  - {Type: Tech, Id: testgame.tech.radio, SchemaVersion: 1, Year: 1930}\n")));
    EXPECT_NE(FingerprintOf(more), reference);

    const auto schemas = TestSchemas();
    const auto otherScheme = ContentDatabase::Build("othergame-content", schemas, OneFile());
    ASSERT_TRUE(otherScheme.Succeeded());
    EXPECT_NE(otherScheme.Database->GetFingerprint().Value, reference);

    auto bumped = TestSchemas();
    bumped[1].Version = 2;
    std::string text = OneFile()[0].Text.ToStdString();
    for (auto at = text.find("SchemaVersion: 1"); at != std::string::npos; at = text.find("SchemaVersion: 1", at))
        text.replace(at, 16, "SchemaVersion: 2");
    const auto rebuilt = ContentDatabase::Build(kScheme, bumped, std::vector<ContentSource>{ Source("All.olocontent", text) });
    ASSERT_TRUE(rebuilt.Succeeded()) << FirstError(rebuilt);
    EXPECT_NE(rebuilt.Database->GetFingerprint().Value, reference) << "the same values under another schema version are other content";
}

TEST(ContentDatabaseTest, PresentationFieldsStayOutOfTheFingerprint)
{
    const u64 reference = FingerprintOf(OneFile());
    EXPECT_EQ(FingerprintOf(Edited("Name: Lamp", "Name: Reading lamp")), reference);
    EXPECT_EQ(FingerprintOf(Edited("Color: [0.9, 0.7, 0.1, 1]", "Color: [0.1, 0.1, 0.1, 1]")), reference);
}

// The canonical serialization is pinned: this value changes only with the
// content above, kContentFingerprintVersion or CanonicalHasher, and every
// compiler and platform CI builds must produce it.
TEST(ContentDatabaseTest, TheFingerprintOfFixedContentIsPinned)
{
    const auto result = Build(OneFile());
    ASSERT_TRUE(result.Succeeded()) << FirstError(result);
    const ContentFingerprint& fingerprint = result.Database->GetFingerprint();
    EXPECT_EQ(fingerprint.Scheme.ToView(), kScheme);
    EXPECT_EQ(fingerprint.Version, kContentFingerprintVersion);
    EXPECT_EQ(fingerprint.DefinitionCount, 5u);

    // The documented sequence (docs/guides/content-definitions.md#the-fingerprint),
    // written out by hand for this content: the implementation must hash exactly it.
    CanonicalHasher expected(0);
    expected.WriteString("olo-content");
    expected.WriteU32(1);
    expected.WriteString(kScheme);
    expected.BeginSection("Gadget");
    expected.WriteU32(2); // schema version
    expected.WriteU32(6); // gameplay fields, by name: Name and Color are presentation
    for (const auto& [name, kind] : std::vector<std::pair<std::string_view, ContentFieldKind>>{
             { "Category", ContentFieldKind::Enum },
             { "Cost", ContentFieldKind::Integer },
             { "Indoor", ContentFieldKind::Bool },
             { "RequiresTech", ContentFieldKind::ReferenceList },
             { "Size", ContentFieldKind::Vec3 },
             { "Weight", ContentFieldKind::Number } })
    {
        expected.WriteString(name);
        expected.WriteU8(static_cast<u8>(kind));
    }
    expected.WriteU64(2);
    expected.WriteString("testgame.gadget.crane"); // IDs ascending
    expected.WriteString("Large");
    expected.WriteI64(90000);
    expected.WriteBool(false);
    expected.WriteU64(0);
    expected.WriteF64(4.0);
    expected.WriteF64(30.0);
    expected.WriteF64(4.0);
    expected.WriteF64(80.0);
    expected.WriteString("testgame.gadget.lamp");
    expected.WriteString("Small");
    expected.WriteI64(450);
    expected.WriteBool(false); // default
    expected.WriteU64(1);
    expected.WriteString("testgame.tech.electric");
    expected.WriteF64(1.0);
    expected.WriteF64(2.5);
    expected.WriteF64(1.0);
    expected.WriteF64(1.5); // default
    expected.BeginSection("Tech");
    expected.WriteU32(1);
    expected.WriteU32(3);
    for (const auto& [name, kind] : std::vector<std::pair<std::string_view, ContentFieldKind>>{
             { "Prerequisites", ContentFieldKind::ReferenceList },
             { "Successor", ContentFieldKind::Reference },
             { "Year", ContentFieldKind::Integer } })
    {
        expected.WriteString(name);
        expected.WriteU8(static_cast<u8>(kind));
    }
    expected.WriteU64(3);
    for (const auto& [id, prerequisite, year] : std::vector<std::tuple<std::string_view, std::string_view, i64>>{
             { "testgame.tech.electric", "testgame.tech.steam", 1925 },
             { "testgame.tech.none", "", 1900 },
             { "testgame.tech.steam", "", 1910 } })
    {
        expected.WriteString(id);
        expected.WriteU64(prerequisite.empty() ? 0 : 1);
        if (!prerequisite.empty())
            expected.WriteString(prerequisite);
        expected.WriteString("testgame.tech.none");
        expected.WriteI64(year);
    }
    EXPECT_EQ(fingerprint.Value, expected.Finish()) << result.Database->DescribeCanonicalForm();

    // And the value itself, so a change to CanonicalHasher or a platform that
    // hashes differently is caught too.
    EXPECT_EQ(fingerprint.ToString(), "testgame-content-v1:1ad4e8fa8f6ab3c1") << result.Database->DescribeCanonicalForm();

    const std::string canonical = result.Database->DescribeCanonicalForm();
    EXPECT_NE(canonical.find("section \"Gadget\""), std::string::npos) << canonical;
    EXPECT_EQ(canonical.find("Name"), std::string::npos) << "a presentation field is not part of the canonical form";
    EXPECT_NE(canonical.find("    Weight 0x3ff8000000000000"), std::string::npos) << canonical;
}

// ── Loose and cooked: the same files through AssetManager and a pack ────────

TEST(ContentDefinitionsAssetTest, LooseAndCookedContentGiveTheSameFingerprint)
{
    namespace fs = std::filesystem;
    const fs::path dir = OloEngine::Tests::TempDir() / "ContentLooseVsCooked";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "Assets" / "Content" / "Techs", ec);
    ASSERT_FALSE(ec) << ec.message();
    WriteProject(dir, "ContentLooseVsCooked");
    WriteText(dir / "Assets" / "Content" / "Gadgets.olocontent", File(kGadgets));
    WriteText(dir / "Assets" / "Content" / "Techs" / "Early.olocontent", File(kTechs));
    WriteText(dir / "Assets" / "Content" / "Techs" / "None.olocontent", File(kTechNone));

    const ProjectStateGuard restoreProject;
    ASSERT_TRUE(Project::Load(dir / "Test.oloproj"));
    auto editorAssets = Ref<EditorAssetManager>::Create();
    editorAssets->Initialize(/*startFileWatcher=*/false); // registers the three files by extension
    Project::SetAssetManager(editorAssets);
    ASSERT_TRUE(editorAssets->SerializeAssetRegistry());

    const auto schemas = TestSchemas();
    const CollectedContentSources loose = CollectContentSourcesFromAssetManager();
    ASSERT_TRUE(loose.Errors.IsEmpty());
    ASSERT_EQ(loose.Sources.Num(), 3);
    EXPECT_EQ(loose.Sources[0].Path.ToView(), "Assets/Content/Gadgets.olocontent") << "project-relative, forward slashes, sorted";
    const auto looseDb = ContentDatabase::Build(kScheme, schemas, { loose.Sources.GetData(), static_cast<sizet>(loose.Sources.Num()) });
    ASSERT_TRUE(looseDb.Succeeded()) << FirstError(looseDb);
    EXPECT_EQ(looseDb.Database->GetFingerprint().Value, FingerprintOf(OneFile())) << "the files on disk are the reference content";

    AssetRegistry registry;
    for (const AssetHandle handle : AssetManager::GetAllAssetsWithType<ContentDefinitionsAsset>())
        registry.AddAsset(editorAssets->GetMetadata(handle));
    AssetPackBuilder::BuildSettings settings;
    settings.m_OutputPath = dir / "Content.olopack";
    settings.m_CompressAssets = false;
    settings.m_IncludeScriptModule = false;
    std::atomic<f32> progress = 0.0f;
    const auto built = AssetPackBuilder::BuildFromRegistry(registry, settings, progress);
    ASSERT_TRUE(built.m_Success) << built.m_ErrorMessage;
    EXPECT_EQ(built.m_FailedAssetCount, 0u);

    auto runtimeAssets = Ref<RuntimeAssetManager>::Create(/*autoLoadDefaultPack=*/false);
    ASSERT_TRUE(runtimeAssets->LoadAssetPack(settings.m_OutputPath));
    Project::SetAssetManager(runtimeAssets);
    const CollectedContentSources cooked = CollectContentSourcesFromAssetManager();
    EXPECT_TRUE(cooked.Errors.IsEmpty());
    ASSERT_EQ(cooked.Sources.Num(), 3);
    for (i32 i = 0; i < 3; ++i)
    {
        EXPECT_EQ(cooked.Sources[i].Path, loose.Sources[i].Path) << "the pack keeps the path messages name";
        EXPECT_EQ(cooked.Sources[i].Text, loose.Sources[i].Text);
    }
    const auto cookedDb = ContentDatabase::Build(kScheme, schemas, { cooked.Sources.GetData(), static_cast<sizet>(cooked.Sources.Num()) });
    ASSERT_TRUE(cookedDb.Succeeded()) << FirstError(cookedDb);
    EXPECT_EQ(cookedDb.Database->GetFingerprint(), looseDb.Database->GetFingerprint());

    Project::SetAssetManager(editorAssets);
    runtimeAssets.Reset();
    editorAssets.Reset();
    Project::Unload();
    fs::remove_all(dir, ec);
}

// ── The host: the API saves, traces, experiments and feedback read ──────────

// A packed record is read only inside its own bytes: a string length that runs
// past the record (into the next record of the whole-pack stream) and a length
// prefix cut off at the end of the file are refused, and a valid record reads.
TEST(ContentDefinitionsAssetTest, APackedRecordIsReadOnlyInsideItsOwnBytes)
{
    namespace fs = std::filesystem;
    const fs::path dir = OloEngine::Tests::TempDir() / "ContentPackRecordBounds";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    ASSERT_FALSE(ec) << ec.message();

    const auto appendString = [](std::string& bytes, std::string_view text, u64 length)
    {
        for (int i = 0; i < 8; ++i)
            bytes.push_back(static_cast<char>((length >> (8 * i)) & 0xFF));
        bytes.append(text);
    };
    const std::string path = "Assets/All.olocontent";
    const std::string text = "Definitions: []\n";
    const std::string nextRecord = "NEXT-RECORD-BYTES-THAT-ARE-NOT-THIS-ONE";

    const auto readBack = [&](const std::string& bytes, u64 packedSize) -> Ref<Asset>
    {
        const fs::path file = dir / "record.bin";
        {
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        }
        FileStreamReader reader(file);
        AssetPackFile::AssetInfo info{};
        info.Handle = AssetHandle(42);
        info.PackedOffset = 0;
        info.PackedSize = packedSize;
        info.Type = AssetType::ContentDefinitions;
        return ContentDefinitionsSerializer().DeserializeFromAssetPack(reader, info);
    };

    std::string valid;
    appendString(valid, path, path.size());
    appendString(valid, text, text.size());
    const u64 validSize = valid.size();
    const Ref<Asset> good = readBack(valid + nextRecord, validSize);
    ASSERT_TRUE(good) << "a valid record";
    EXPECT_EQ(good.As<ContentDefinitionsAsset>()->GetText().ToView(), text);

    // The text's length claims the next record's bytes too; the file holds them.
    std::string overlong;
    appendString(overlong, path, path.size());
    appendString(overlong, text, text.size() + nextRecord.size());
    EXPECT_FALSE(readBack(overlong + nextRecord, validSize)) << "a length past the record was read from the next record";

    // A record whose declared size runs past the end of the file is refused before
    // any length is decoded, even when the bytes that are there read cleanly.
    EXPECT_FALSE(readBack(valid, validSize + 100)) << "a record past the end of the pack was read";

    // The second length prefix is cut off at the end of the file.
    std::string truncated;
    appendString(truncated, path, path.size());
    truncated.append("\x05\x00\x00", 3);
    EXPECT_FALSE(readBack(truncated, truncated.size())) << "a cut-off length prefix was used";

    // A record whose offset and size overflow u64 is refused before any read.
    {
        const fs::path file = dir / "record.bin";
        {
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            out.write(valid.data(), static_cast<std::streamsize>(valid.size()));
        }
        FileStreamReader reader(file);
        AssetPackFile::AssetInfo info{};
        info.Handle = AssetHandle(42);
        info.PackedOffset = 8;
        info.PackedSize = std::numeric_limits<u64>::max();
        info.Type = AssetType::ContentDefinitions;
        EXPECT_FALSE(ContentDefinitionsSerializer().DeserializeFromAssetPack(reader, info));
    }

    // A text one byte over kMaxContentFileBytes is refused, loose and packed: past
    // what FString holds it was silently emptied or cut.
    {
        const std::string oversize(static_cast<sizet>(kMaxContentFileBytes) + 1, '#');
        const fs::path loose = dir / "Huge.olocontent";
        {
            std::ofstream out(loose, std::ios::binary | std::ios::trunc);
            out.write(oversize.data(), static_cast<std::streamsize>(oversize.size()));
        }
        EXPECT_FALSE(ReadContentFile(loose).has_value()) << "a definition file over the size limit was read";
        const std::string atLimit(static_cast<sizet>(kMaxContentFileBytes), '#');
        {
            std::ofstream out(loose, std::ios::binary | std::ios::trunc);
            out.write(atLimit.data(), static_cast<std::streamsize>(atLimit.size()));
        }
        EXPECT_TRUE(ReadContentFile(loose).has_value()) << "a file at the limit is read";

        std::string record;
        appendString(record, path, path.size());
        appendString(record, oversize, oversize.size());
        EXPECT_FALSE(readBack(record, record.size())) << "a packed text over the size limit was read";
    }
    fs::remove_all(dir, ec);
}

// Cooking refuses an empty definition file by name (the reader refuses an empty
// record, so the pack would carry a file no runtime can load), and two packed
// records that share a path are two files: both reach the database.
TEST(ContentDefinitionsAssetTest, CookingRefusesAnEmptyFileAndKeepsEveryPackedRecord)
{
    namespace fs = std::filesystem;
    const fs::path root = OloEngine::Tests::TempDir() / "ContentCookingRecords";
    std::error_code ec;
    fs::remove_all(root, ec);
    const ProjectStateGuard restoreProject;

    // Builds `dir`'s definition files into `pack`.
    const auto buildPack = [](const fs::path& dir, const fs::path& pack) -> AssetPackBuilder::BuildResult
    {
        if (!Project::Load(dir / "Test.oloproj"))
            return { false, "the project did not load" };
        auto editorAssets = Ref<EditorAssetManager>::Create();
        editorAssets->Initialize(/*startFileWatcher=*/false);
        Project::SetAssetManager(editorAssets);
        AssetRegistry registry;
        for (const AssetHandle handle : AssetManager::GetAllAssetsWithType<ContentDefinitionsAsset>())
            registry.AddAsset(editorAssets->GetMetadata(handle));
        AssetPackBuilder::BuildSettings settings;
        settings.m_OutputPath = pack;
        settings.m_CompressAssets = false;
        settings.m_IncludeScriptModule = false;
        std::atomic<f32> progress = 0.0f;
        return AssetPackBuilder::BuildFromRegistry(registry, settings, progress);
    };
    const auto succeeded = [](const AssetPackBuilder::BuildResult& built)
    { return built.m_Success && built.m_FailedAssetCount == 0; };

    // An empty file fails the cook.
    {
        const fs::path dir = root / "Empty";
        fs::create_directories(dir / "Assets", ec);
        ASSERT_FALSE(ec) << ec.message();
        WriteProject(dir, "ContentCookingEmpty");
        WriteText(dir / "Assets" / "Good.olocontent", "Definitions: []\n");
        const auto control = buildPack(dir, root / "Control.olopack");
        EXPECT_TRUE(succeeded(control)) << "control: a `Definitions: []` file cooks: " << control.m_ErrorMessage;
        Project::Unload();

        // The same project with an empty file beside the good one: the build fails at
        // the cook of that file (it loaded, so it is not a failed asset), and says so.
        WriteText(dir / "Assets" / "Empty.olocontent", "");
        const auto built = buildPack(dir, root / "Empty.olopack");
        EXPECT_FALSE(built.m_Success) << "an empty definition file was cooked";
        EXPECT_EQ(built.m_FailedAssetCount, 0u) << "the empty file failed to load instead of failing the cook";
        EXPECT_NE(built.m_ErrorMessage.find("Empty.olocontent"), std::string::npos) << built.m_ErrorMessage;
        EXPECT_EQ(built.m_ErrorMessage.find("Good.olocontent"), std::string::npos) << built.m_ErrorMessage;
        Project::Unload();
    }

    // Two packs that each hold Assets/All.olocontent, with different definitions.
    const fs::path first = root / "First";
    const fs::path second = root / "Second";
    for (const fs::path& dir : { first, second })
    {
        fs::create_directories(dir / "Assets", ec);
        ASSERT_FALSE(ec) << ec.message();
        WriteProject(dir, "ContentCookingSamePath");
    }
    WriteText(first / "Assets" / "All.olocontent", File(kGadgets));
    WriteText(second / "Assets" / "All.olocontent", File(std::string(kTechs) + std::string(kTechNone)));
    ASSERT_TRUE(succeeded(buildPack(first, root / "First.olopack")));
    ASSERT_TRUE(succeeded(buildPack(second, root / "Second.olopack")));

    auto runtimeAssets = Ref<RuntimeAssetManager>::Create(/*autoLoadDefaultPack=*/false);
    ASSERT_TRUE(runtimeAssets->LoadAssetPack(root / "First.olopack"));
    ASSERT_TRUE(runtimeAssets->LoadAssetPack(root / "Second.olopack"));
    Project::SetAssetManager(runtimeAssets);
    const CollectedContentSources cooked = CollectContentSourcesFromAssetManager();
    EXPECT_TRUE(cooked.Errors.IsEmpty());
    ASSERT_EQ(cooked.Sources.Num(), 2) << "a packed record that shares another's path was dropped as if it were a link";
    EXPECT_EQ(cooked.Sources[0].Path, cooked.Sources[1].Path);
    const auto db = ContentDatabase::Build(kScheme, TestSchemas(), { cooked.Sources.GetData(), static_cast<sizet>(cooked.Sources.Num()) });
    ASSERT_TRUE(db.Succeeded()) << FirstError(db);
    EXPECT_EQ(db.Database->GetFingerprint().Value, FingerprintOf(OneFile())) << "both records' definitions are in the content";

    runtimeAssets.Reset();
    Project::Unload();
    fs::remove_all(root, ec);
}

// A save goes on with changed content only where the module names the content it was made with
// (GameModuleRegistry::AddLoadedContent); any other older content is refused as before.
TEST(GameContentHostTest, ASaveOfOlderContentLoadsOnlyIfTheModuleNamesThatContent)
{
    namespace fs = std::filesystem;
    const fs::path dir = OloEngine::Tests::TempDir() / "ContentHostOlderSave";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "Assets" / "Content", ec);
    ASSERT_FALSE(ec) << ec.message();
    WriteProject(dir, "ContentHostOlderSave");
    WriteText(dir / "Assets" / "Content" / "All.olocontent", OneFile()[0].Text.ToView());
    const ProjectStateGuard restoreProject;
    ASSERT_TRUE(Project::Load(dir / "Test.oloproj"));

    static std::string s_Named;
    s_Named.clear();
    const auto registerGame = [](GameModuleRegistry& registry)
    {
        registry.SetContentScheme(std::string(kScheme));
        for (ContentTypeSchema& schema : TestSchemas())
            registry.AddContentType(std::move(schema));
        if (!s_Named.empty())
            registry.AddLoadedContent(s_Named);
    };
    auto scene = Scene::Create();
    scene->SetRenderingEnabled(false);
    std::vector<u8> save;
    std::string saved;
    {
        GameModuleHost::ScopedModuleForTesting module("ContentHostOlderSaveGame", registerGame);
        ASSERT_TRUE(module.IsInstalled());
        save = SaveGameSerializer::CaptureSceneState(*scene);
        ASSERT_FALSE(save.empty());
        saved = GameModuleHost::GetActiveContent()->Database->GetFingerprint().ToString();
        SaveGameHeader header;
        SaveGameManager::StampGameModule(header, *scene);
        header.PayloadUncompressedSize = save.size();
        fs::create_directories(SaveGameManager::GetSaveDirectory(), ec);
        ASSERT_TRUE(SaveGameFile::Write(SaveGameManager::GetSaveFilePath("older"), header, SaveGameMetadata{}, {}, save));
    }
    WriteText(dir / "Assets" / "Content" / "Radio.olocontent", File("\n  - {Type: Tech, Id: testgame.tech.radio, SchemaVersion: 1, Year: 1930}\n"));
    const auto restore = [&](const std::string& named)
    {
        s_Named = named;
        GameModuleHost::ScopedModuleForTesting module("ContentHostOlderSaveGame", registerGame);
        EXPECT_TRUE(module.IsInstalled());
        auto into = Scene::Create();
        into->SetRenderingEnabled(false);
        const auto result = SaveGameSerializer::Restore(*into, save);
        const auto listed = SaveGameManager::EnumerateSaves();
        EXPECT_EQ(listed.size(), 1u);
        EXPECT_TRUE(!listed.empty() && listed.front().Compatible == (result == SaveGameRestoreResult::Restored)) << "the load list says what the load does";
        if (result == SaveGameRestoreResult::Restored)
        {
            EXPECT_EQ(GameModuleHost::GetSceneContentFingerprint(*into)->ToString(), GameModuleHost::GetActiveContent()->Database->GetFingerprint().ToString())
                << "the world goes on with the content there is";
        }
        return result;
    };
    EXPECT_EQ(restore({}), SaveGameRestoreResult::Refused) << "no older content named";
    EXPECT_EQ(restore("testgame-content-v1:0123456789abcdef"), SaveGameRestoreResult::Refused) << "another one named";
    EXPECT_EQ(restore(saved), SaveGameRestoreResult::Restored);
    WriteText(dir / "Assets" / "Content" / "Broken.olocontent", File("\n  - {Type: Tech, Id: broken}\n"));
    EXPECT_EQ(restore(saved), SaveGameRestoreResult::Refused) << "there is no usable content to go on with";
}

TEST(GameContentHostTest, TheActiveContentFingerprintFollowsTheProjectsFiles)
{
    namespace fs = std::filesystem;
    const fs::path dir = OloEngine::Tests::TempDir() / "ContentHost";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "Assets", ec);
    ASSERT_FALSE(ec) << ec.message();
    WriteProject(dir, "ContentHost");
    WriteText(dir / "Assets" / "All.olocontent", OneFile()[0].Text.ToView());

    const ProjectStateGuard restoreProject;
    ASSERT_TRUE(Project::Load(dir / "Test.oloproj"));
    auto editorAssets = Ref<EditorAssetManager>::Create();
    editorAssets->Initialize(/*startFileWatcher=*/false);
    Project::SetAssetManager(editorAssets);

    std::string reason;
    EXPECT_FALSE(GameModuleHost::GetActiveContentFingerprint(&reason).has_value()) << "no module is active yet";
    EXPECT_NE(reason.find("No game module is active"), std::string::npos) << reason;

    {
        GameModuleHost::ScopedModuleForTesting withoutContent("ContentHostNoContent", [](GameModuleRegistry&) {});
        ASSERT_TRUE(withoutContent.IsInstalled());
        EXPECT_FALSE(GameModuleHost::GetActiveContentFingerprint(&reason).has_value());
        EXPECT_NE(reason.find("declares no content types"), std::string::npos) << reason;
    }

    {
        GameModuleHost::ScopedModuleForTesting module("ContentHostGame", [](GameModuleRegistry& registry)
                                                      {
                                                          registry.SetContentScheme(std::string(kScheme));
                                                          for (ContentTypeSchema& schema : TestSchemas())
                                                              registry.AddContentType(std::move(schema)); });
        ASSERT_TRUE(module.IsInstalled());
        // The first read builds (and loads the definition assets); the next reads
        // of unchanged files serve that same build.
        const Ref<GameContentState> built = GameModuleHost::GetActiveContent();
        ASSERT_NE(built->Database, nullptr) << built->Reason.ToView();
        EXPECT_EQ(GameModuleHost::GetActiveContent().Raw(), built.Raw()) << "unchanged files are not rebuilt";
        EXPECT_EQ(GameModuleHost::GetLastActiveContent().Raw(), built.Raw());
        const auto first = GameModuleHost::GetActiveContentFingerprint(&reason);
        ASSERT_TRUE(first.has_value()) << reason;
        EXPECT_EQ(first->Value, FingerprintOf(OneFile()));
        EXPECT_EQ(first->DefinitionCount, 5u);

        // A new definition file appears: the next read sees it.
        WriteText(dir / "Assets" / "Radio.olocontent", File("\n  - {Type: Tech, Id: testgame.tech.radio, SchemaVersion: 1, Year: 1930}\n"));
        ASSERT_NE(static_cast<u64>(editorAssets->ImportAsset(dir / "Assets" / "Radio.olocontent")), 0u);
        const auto second = GameModuleHost::GetActiveContentFingerprint(&reason);
        ASSERT_TRUE(second.has_value()) << reason;
        EXPECT_NE(second->Value, first->Value);
        EXPECT_EQ(second->DefinitionCount, 6u);
        // The rebuild a fingerprint query triggers moves the revision C# reads as
        // GameContent.Revision, the value the build mode checks before a click pays.
        EXPECT_NE(GameModuleHost::GetActiveContent()->Revision, built->Revision);
        EXPECT_NE(built->Revision, 0u);

        // A broken file refuses the whole content, with the file in the reason.
        WriteText(dir / "Assets" / "Broken.olocontent", File("\n  - {Type: Tech, Id: testgame.tech.broken, SchemaVersion: 1, Year: 1700}\n"));
        ASSERT_NE(static_cast<u64>(editorAssets->ImportAsset(dir / "Assets" / "Broken.olocontent")), 0u);
        const Ref<GameContentState> refused = GameModuleHost::GetActiveContent();
        EXPECT_EQ(refused->Database, nullptr);
        ASSERT_EQ(refused->Errors.Num(), 1);
        EXPECT_NE(refused->Reason.ToView().find("Assets/Broken.olocontent"), std::string_view::npos) << refused->Reason.ToView();
        EXPECT_FALSE(GameModuleHost::GetActiveContentFingerprint(&reason).has_value());
        EXPECT_EQ(reason, refused->Reason.ToView());

        // A loose definition file deleted outside the editor (its watcher ignores
        // removals, so it stays registered) takes its definitions with it.
        fs::remove(dir / "Assets" / "Broken.olocontent", ec);
        const auto afterDelete = GameModuleHost::GetActiveContentFingerprint(&reason);
        ASSERT_TRUE(afterDelete.has_value()) << reason;
        EXPECT_EQ(afterDelete->Value, second->Value) << "the content is back to the six definitions before the broken file";

        // A path that stops being a readable file (here: a directory took its
        // place) must not leave the previous, usable content in service: it
        // refuses, naming the file, before any reload is asked for.
        const AssetHandle radio = editorAssets->ImportAsset(dir / "Assets" / "Radio.olocontent");
        ASSERT_NE(GameModuleHost::GetActiveContent()->Database, nullptr) << "usable content before the path changed";
        fs::remove(dir / "Assets" / "Radio.olocontent", ec);
        fs::create_directory(dir / "Assets" / "Radio.olocontent", ec);
        ASSERT_FALSE(ec) << ec.message();
        const Ref<GameContentState> notAFile = GameModuleHost::GetActiveContent();
        EXPECT_EQ(notAFile->Database, nullptr);
        EXPECT_NE(notAFile->Reason.ToView().find("Assets/Radio.olocontent"), std::string_view::npos) << notAFile->Reason.ToView();
        EXPECT_NE(notAFile->Reason.ToView().find("no longer a readable file"), std::string_view::npos) << notAFile->Reason.ToView();

        // A reload that fails while a regular file is there (here: over the size
        // limit, so the loader refuses it): the manager caches a generic
        // placeholder in the asset's place, and content must read that as a file it
        // cannot load.
        fs::remove(dir / "Assets" / "Radio.olocontent", ec);
        ASSERT_FALSE(ec) << ec.message();
        WriteText(dir / "Assets" / "Radio.olocontent", std::string(static_cast<sizet>(kMaxContentFileBytes) + 1, '#'));
        (void)editorAssets->ReloadData(radio);
        const Ref<GameContentState> unloadable = GameModuleHost::GetActiveContent();
        EXPECT_EQ(unloadable->Database, nullptr);
        EXPECT_NE(unloadable->Reason.ToView().find("Assets/Radio.olocontent"), std::string_view::npos) << unloadable->Reason.ToView();
        EXPECT_NE(unloadable->Reason.ToView().find("could not be loaded"), std::string_view::npos) << unloadable->Reason.ToView();
    }

    // A module that declares content but whose project has no definition file is
    // refused, not given an empty content with a normal-looking fingerprint.
    {
        const fs::path empty = OloEngine::Tests::TempDir() / "ContentHostEmpty";
        fs::remove_all(empty, ec);
        fs::create_directories(empty / "Assets", ec);
        WriteProject(empty, "ContentHostEmpty");
        ASSERT_TRUE(Project::Load(empty / "Test.oloproj"));
        auto emptyAssets = Ref<EditorAssetManager>::Create();
        emptyAssets->Initialize(/*startFileWatcher=*/false);
        Project::SetAssetManager(emptyAssets);
        GameModuleHost::ScopedModuleForTesting module("ContentHostEmptyGame", [](GameModuleRegistry& registry)
                                                      {
                                                          registry.SetContentScheme(std::string(kScheme));
                                                          for (ContentTypeSchema& schema : TestSchemas())
                                                              registry.AddContentType(std::move(schema)); });
        ASSERT_TRUE(module.IsInstalled());
        EXPECT_FALSE(GameModuleHost::GetActiveContentFingerprint(&reason).has_value());
        EXPECT_NE(reason.find("holds no .olocontent definition file"), std::string::npos) << reason;
    }

    // A module whose schemas are wrong never installs.
    GameModuleHost::ScopedModuleForTesting broken("ContentHostBroken", [](GameModuleRegistry& registry)
                                                  {
                                                      registry.SetContentScheme(std::string(kScheme));
                                                      ContentTypeSchema schema = TestSchemas()[0];
                                                      schema.Fields.Add(ContentFieldSchema::Reference("Part", "Widget"));
                                                      registry.AddContentType(std::move(schema)); });
    EXPECT_FALSE(broken.IsInstalled());

    editorAssets.Reset();
    Project::Unload();
    fs::remove_all(dir, ec);
}

// Without an asset manager (the headless OloServer, which must not load GPU
// assets) the host reads the project's definition files from disk: the same text,
// the same names, the same fingerprint, and a changed file is seen.
TEST(GameContentHostTest, WithoutAnAssetManagerTheProjectsFilesAreReadFromDisk)
{
    namespace fs = std::filesystem;
    const fs::path dir = OloEngine::Tests::TempDir() / "ContentHostNoManager";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "Assets" / "Content", ec);
    ASSERT_FALSE(ec) << ec.message();
    WriteProject(dir, "ContentHostNoManager");
    WriteText(dir / "Assets" / "Content" / "All.olocontent", OneFile()[0].Text.ToView());
    const ProjectStateGuard restoreProject;
    // Opened through a spelling of its folder that resolves to another text, as
    // Windows CI's 8.3 temp path (`RUNNER~1` for `runneradmin`) does: the project
    // directory keeps the spelling, the asset directory is resolved, and the names
    // below must still be project-relative. Windows: other letter case; elsewhere:
    // a directory symlink.
#ifdef _WIN32
    std::string aliasName = dir.filename().string();
    std::ranges::transform(aliasName, aliasName.begin(), [](unsigned char c)
                           { return static_cast<char>(std::toupper(c)); });
    const fs::path alias = dir.parent_path() / aliasName;
#else
    const fs::path alias = dir.parent_path() / "ContentHostNoManagerAlias";
    fs::remove(alias, ec);
    fs::create_directory_symlink(dir, alias, ec);
    ASSERT_FALSE(ec) << ec.message();
#endif
    ASSERT_NE(fs::weakly_canonical(alias).generic_string(), alias.generic_string()) << "the alias must resolve to another text";
    ASSERT_TRUE(Project::Load(alias / "Test.oloproj"));
    ASSERT_FALSE(Project::HasAssetManager());

    {
        GameModuleHost::ScopedModuleForTesting module("ContentHostNoManagerGame", [](GameModuleRegistry& registry)
                                                      {
                                                          registry.SetContentScheme(std::string(kScheme));
                                                          for (ContentTypeSchema& schema : TestSchemas())
                                                              registry.AddContentType(std::move(schema)); });
        ASSERT_TRUE(module.IsInstalled());
        const Ref<GameContentState> first = GameModuleHost::GetActiveContent();
        ASSERT_NE(first->Database, nullptr) << first->Reason.ToView();
        EXPECT_EQ(first->Database->GetFingerprint().Value, FingerprintOf(OneFile()));
        EXPECT_EQ(first->Database->Find("testgame.gadget.lamp")->SourcePath.ToView(), "Assets/Content/All.olocontent")
            << "named as the asset manager names a loose file";
        EXPECT_EQ(GameModuleHost::GetActiveContent().Raw(), first.Raw()) << "unchanged files are not read again";

        // Upper case on purpose: the editor's classifier ignores the extension's case,
        // so the server's walk must read this file too.
        WriteText(dir / "Assets" / "Content" / "Radio.OLOCONTENT",
                  File("\n  - {Type: Tech, Id: testgame.tech.radio, SchemaVersion: 1, Year: 1930}\n"));
        std::string reason;
        const auto second = GameModuleHost::GetActiveContentFingerprint(&reason);
        ASSERT_TRUE(second.has_value()) << reason;
        EXPECT_EQ(second->DefinitionCount, 6u);

        // A same-length edit that keeps the file's time is still a change: the key
        // is the bytes, not the size and time.
        const fs::path radio = dir / "Assets" / "Content" / "Radio.OLOCONTENT";
        const auto written = fs::last_write_time(radio, ec);
        ASSERT_FALSE(ec) << ec.message();
        const auto sizeBefore = fs::file_size(radio, ec);
        ASSERT_FALSE(ec) << ec.message();
        WriteText(radio, File("\n  - {Type: Tech, Id: testgame.tech.radio, SchemaVersion: 1, Year: 1931}\n"));
        fs::last_write_time(radio, written, ec);
        ASSERT_FALSE(ec) << ec.message();
        ASSERT_EQ(fs::file_size(radio, ec), sizeBefore) << "the edit must keep the length";
        const auto restored = fs::last_write_time(radio, ec);
        ASSERT_FALSE(ec) << ec.message();
        ASSERT_EQ(restored, written) << "the file's time was not restored, so this would not test a same-time edit";
        const auto third = GameModuleHost::GetActiveContentFingerprint(&reason);
        ASSERT_TRUE(third.has_value()) << reason;
        EXPECT_NE(third->Value, second->Value) << "Year 1930 -> 1931, same length, same time";
    }

    Project::Unload();
#ifndef _WIN32
    fs::remove(alias, ec);
#endif
    fs::remove_all(dir, ec);
}

// A loose definition file deleted while the content is being built, after it was
// read and before the rebuild key is stored, must still be noticed on the next
// read: the stored key keeps the presence seen before the build.
TEST(GameContentHostTest, AFileDeletedDuringABuildIsSeenOnTheNextRead)
{
    namespace fs = std::filesystem;
    const fs::path dir = OloEngine::Tests::TempDir() / "ContentHostDeleteDuringBuild";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "Assets", ec);
    ASSERT_FALSE(ec) << ec.message();
    WriteProject(dir, "ContentHostDeleteDuringBuild");
    WriteText(dir / "Assets" / "All.olocontent", OneFile()[0].Text.ToView());
    WriteText(dir / "Assets" / "Radio.olocontent", File("\n  - {Type: Tech, Id: testgame.tech.radio, SchemaVersion: 1, Year: 1930}\n"));

    const ProjectStateGuard restoreProject;
    ASSERT_TRUE(Project::Load(dir / "Test.oloproj"));
    auto editorAssets = Ref<EditorAssetManager>::Create();
    editorAssets->Initialize(/*startFileWatcher=*/false);
    Project::SetAssetManager(editorAssets);

    {
        GameModuleHost::ScopedModuleForTesting module("ContentHostDeleteDuringBuildGame", [](GameModuleRegistry& registry)
                                                      {
                                                          registry.SetContentScheme(std::string(kScheme));
                                                          for (ContentTypeSchema& schema : TestSchemas())
                                                              registry.AddContentType(std::move(schema)); });
        ASSERT_TRUE(module.IsInstalled());
        struct ClearHook
        {
            ~ClearHook()
            {
                GameModuleHost::SetContentBuildHookForTesting({});
            }
        } clearHook;

        const fs::path radio = dir / "Assets" / "Radio.olocontent";
        const std::string radioText = File("\n  - {Type: Tech, Id: testgame.tech.radio, SchemaVersion: 1, Year: 1930}\n");
        using Stage = GameModuleHost::ContentBuildStage;

        // The build reads Radio; the hook deletes it before the key is stored.
        GameModuleHost::SetContentBuildHookForTesting([&](Stage stage)
                                                      {
                                                          std::error_code removeEc;
                                                          if (stage == Stage::AfterBuild)
                                                              fs::remove(radio, removeEc); });
        const Ref<GameContentState> during = GameModuleHost::GetActiveContent();
        ASSERT_NE(during->Database, nullptr) << during->Reason.ToView();
        EXPECT_EQ(during->Database->GetFingerprint().DefinitionCount, 6u) << "the build read Radio before it was deleted";
        GameModuleHost::SetContentBuildHookForTesting({});

        const Ref<GameContentState> next = GameModuleHost::GetActiveContent();
        ASSERT_NE(next->Database, nullptr) << next->Reason.ToView();
        EXPECT_NE(next.Raw(), during.Raw()) << "the deletion is seen on the next read";
        EXPECT_EQ(next->Database->GetFingerprint().DefinitionCount, 5u);

        // The other order: Radio is back on disk but the collector does not see it
        // (deleted before collection, restored before the key is stored). The next
        // read must notice it is present and read it again.
        WriteText(radio, radioText);
        const Ref<GameContentState> restored = GameModuleHost::GetActiveContent();
        ASSERT_NE(restored->Database, nullptr) << restored->Reason.ToView();
        ASSERT_EQ(restored->Database->GetFingerprint().DefinitionCount, 6u) << "back to six once Radio is on disk again";
        WriteText(dir / "Assets" / "All.olocontent", Edited("Cost: 450", "Cost: 451")[0].Text.ToView()); // forces a rebuild
        (void)editorAssets->ReloadData(editorAssets->ImportAsset(dir / "Assets" / "All.olocontent"));
        GameModuleHost::SetContentBuildHookForTesting([&](Stage stage)
                                                      {
                                                          std::error_code removeEc;
                                                          if (stage == Stage::BeforeCollect)
                                                              fs::remove(radio, removeEc);
                                                          else
                                                              WriteText(radio, radioText); });
        const Ref<GameContentState> missed = GameModuleHost::GetActiveContent();
        ASSERT_NE(missed->Database, nullptr) << missed->Reason.ToView();
        EXPECT_EQ(missed->Database->GetFingerprint().DefinitionCount, 5u) << "the collector did not see Radio";
        GameModuleHost::SetContentBuildHookForTesting({});
        const Ref<GameContentState> seen = GameModuleHost::GetActiveContent();
        ASSERT_NE(seen->Database, nullptr) << seen->Reason.ToView();
        EXPECT_EQ(seen->Database->GetFingerprint().DefinitionCount, 6u) << "the restored file is read on the next read";

        // A definition file registered while a build runs, after the collector
        // listed the assets: the build did not read it, so the next read must.
        WriteText(dir / "Assets" / "All.olocontent", OneFile()[0].Text.ToView()); // forces a rebuild
        (void)editorAssets->ReloadData(editorAssets->ImportAsset(dir / "Assets" / "All.olocontent"));
        const fs::path phone = dir / "Assets" / "Phone.olocontent";
        WriteText(phone, File("\n  - {Type: Tech, Id: testgame.tech.phone, SchemaVersion: 1, Year: 1940}\n"));
        GameModuleHost::SetContentBuildHookForTesting([&](Stage stage)
                                                      {
                                                          if (stage == Stage::AfterBuild)
                                                              (void)editorAssets->ImportAsset(phone); });
        const Ref<GameContentState> beforeRegistration = GameModuleHost::GetActiveContent();
        ASSERT_NE(beforeRegistration->Database, nullptr) << beforeRegistration->Reason.ToView();
        EXPECT_EQ(beforeRegistration->Database->Find("testgame.tech.phone"), nullptr) << "registered after the collector looked";
        GameModuleHost::SetContentBuildHookForTesting({});
        const Ref<GameContentState> afterRegistration = GameModuleHost::GetActiveContent();
        ASSERT_NE(afterRegistration->Database, nullptr) << afterRegistration->Reason.ToView();
        EXPECT_NE(afterRegistration->Database->Find("testgame.tech.phone"), nullptr) << "the asset registered during the build is read on the next read";
        EXPECT_EQ(afterRegistration->Database->GetFingerprint().DefinitionCount, 7u);

        // A loaded definition file replaced by a directory: the content is refused by
        // name, not served from the cached object; a file again, and it reads.
        fs::remove(radio, ec);
        ASSERT_FALSE(ec) << ec.message();
        fs::create_directory(radio, ec);
        ASSERT_FALSE(ec) << ec.message();
        const Ref<GameContentState> replaced = GameModuleHost::GetActiveContent();
        EXPECT_EQ(replaced->Database, nullptr) << "a definition file that is now a directory was served from the cache";
        EXPECT_NE(replaced->Reason.ToView().find("Radio.olocontent"), std::string_view::npos) << replaced->Reason.ToView();
        // A file again, with other text and no file-watcher reload (the watcher is
        // off): the content reads the new text, not the object cached before.
        fs::remove(radio, ec);
        ASSERT_FALSE(ec) << ec.message();
        WriteText(radio, File("\n  - {Type: Tech, Id: testgame.tech.radio, SchemaVersion: 1, Year: 1931}\n"));
        const Ref<GameContentState> fileAgain = GameModuleHost::GetActiveContent();
        ASSERT_NE(fileAgain->Database, nullptr) << fileAgain->Reason.ToView();
        EXPECT_EQ(fileAgain->Database->GetFingerprint().DefinitionCount, 7u);
        EXPECT_EQ(fileAgain->Database->Find("testgame.tech.radio")->GetInteger("Year"), 1931)
            << "the restored file was served from the object cached before it became a directory";

        // The same after a deletion: deleted (left out), then back with other text.
        fs::remove(radio, ec);
        ASSERT_FALSE(ec) << ec.message();
        const Ref<GameContentState> deleted = GameModuleHost::GetActiveContent();
        ASSERT_NE(deleted->Database, nullptr) << deleted->Reason.ToView();
        EXPECT_EQ(deleted->Database->Find("testgame.tech.radio"), nullptr);
        WriteText(radio, File("\n  - {Type: Tech, Id: testgame.tech.radio, SchemaVersion: 1, Year: 1932}\n"));
        const Ref<GameContentState> back = GameModuleHost::GetActiveContent();
        ASSERT_NE(back->Database, nullptr) << back->Reason.ToView();
        ASSERT_NE(back->Database->Find("testgame.tech.radio"), nullptr);
        EXPECT_EQ(back->Database->Find("testgame.tech.radio")->GetInteger("Year"), 1932)
            << "the restored file was served from the object cached before it was deleted";

        // The race: Radio is deleted, another file's change starts a rebuild, and
        // Radio comes back with other text after the host sampled its key but
        // before the collector reads. The collector's own observation decides the
        // reload, so the build reads the new text.
        fs::remove(radio, ec);
        ASSERT_FALSE(ec) << ec.message();
        ASSERT_EQ(GameModuleHost::GetActiveContent()->Database->Find("testgame.tech.radio"), nullptr);
        WriteText(dir / "Assets" / "All.olocontent", Edited("Cost: 450", "Cost: 451")[0].Text.ToView());
        (void)editorAssets->ReloadData(editorAssets->ImportAsset(dir / "Assets" / "All.olocontent"));
        GameModuleHost::SetContentBuildHookForTesting([&](Stage stage)
                                                      {
                                                          if (stage == Stage::BeforeCollect)
                                                              WriteText(radio, File("\n  - {Type: Tech, Id: testgame.tech.radio, SchemaVersion: 1, Year: 1933}\n")); });
        const Ref<GameContentState> racedBack = GameModuleHost::GetActiveContent();
        GameModuleHost::SetContentBuildHookForTesting({});
        ASSERT_NE(racedBack->Database, nullptr) << racedBack->Reason.ToView();
        ASSERT_NE(racedBack->Database->Find("testgame.tech.radio"), nullptr) << "the collector saw Radio back";
        EXPECT_EQ(racedBack->Database->Find("testgame.tech.radio")->GetInteger("Year"), 1933)
            << "a file that came back between the key and the collector was read from the object cached before";
    }

    editorAssets.Reset();
    Project::Unload();
    fs::remove_all(dir, ec);
}

// From disk (no asset manager) the stored key describes the files the build read:
// a file deleted before the walk and restored before the key is stored is read on
// the next call, and one edited after it was read is read again.
TEST(GameContentHostTest, WithoutAnAssetManagerTheKeyDescribesTheFilesTheBuildRead)
{
    namespace fs = std::filesystem;
    const fs::path dir = OloEngine::Tests::TempDir() / "ContentHostDirectoryRace";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "Assets", ec);
    ASSERT_FALSE(ec) << ec.message();
    WriteProject(dir, "ContentHostDirectoryRace");
    WriteText(dir / "Assets" / "All.olocontent", OneFile()[0].Text.ToView());
    const fs::path radio = dir / "Assets" / "Radio.olocontent";
    const std::string radioText = File("\n  - {Type: Tech, Id: testgame.tech.radio, SchemaVersion: 1, Year: 1930}\n");
    WriteText(radio, radioText);

    const ProjectStateGuard restoreProject;
    ASSERT_TRUE(Project::Load(dir / "Test.oloproj"));
    ASSERT_FALSE(Project::HasAssetManager());

    {
        GameModuleHost::ScopedModuleForTesting module("ContentHostDirectoryRaceGame", [](GameModuleRegistry& registry)
                                                      {
                                                          registry.SetContentScheme(std::string(kScheme));
                                                          for (ContentTypeSchema& schema : TestSchemas())
                                                              registry.AddContentType(std::move(schema)); });
        ASSERT_TRUE(module.IsInstalled());
        struct ClearHook
        {
            ~ClearHook()
            {
                GameModuleHost::SetContentBuildHookForTesting({});
            }
        } clearHook;
        using Stage = GameModuleHost::ContentBuildStage;

        GameModuleHost::SetContentBuildHookForTesting([&](Stage stage)
                                                      {
                                                          std::error_code removeEc;
                                                          if (stage == Stage::BeforeCollect)
                                                              fs::remove(radio, removeEc);
                                                          else
                                                              WriteText(radio, radioText); });
        const Ref<GameContentState> missed = GameModuleHost::GetActiveContent();
        ASSERT_NE(missed->Database, nullptr) << missed->Reason.ToView();
        EXPECT_EQ(missed->Database->GetFingerprint().DefinitionCount, 5u) << "the walk did not see Radio";
        GameModuleHost::SetContentBuildHookForTesting({});
        const Ref<GameContentState> seen = GameModuleHost::GetActiveContent();
        ASSERT_NE(seen->Database, nullptr) << seen->Reason.ToView();
        EXPECT_EQ(seen->Database->GetFingerprint().DefinitionCount, 6u) << "Radio, back on disk, is read on the next call";

        GameModuleHost::SetContentBuildHookForTesting([&](Stage stage)
                                                      {
                                                          if (stage == Stage::AfterBuild)
                                                              WriteText(radio, File("\n  - {Type: Tech, Id: testgame.tech.radio, SchemaVersion: 1, Year: 1931}\n")); });
        WriteText(radio, File("\n  - {Type: Tech, Id: testgame.tech.radio, SchemaVersion: 1, Year: 1932}\n"));
        const Ref<GameContentState> edited = GameModuleHost::GetActiveContent();
        ASSERT_NE(edited->Database, nullptr) << edited->Reason.ToView();
        EXPECT_EQ(edited->Database->Find("testgame.tech.radio")->GetInteger("Year"), 1932) << "the build read 1932";
        GameModuleHost::SetContentBuildHookForTesting({});
        const Ref<GameContentState> reread = GameModuleHost::GetActiveContent();
        ASSERT_NE(reread->Database, nullptr) << reread->Reason.ToView();
        EXPECT_EQ(reread->Database->Find("testgame.tech.radio")->GetInteger("Year"), 1931) << "the edit made during the build is read next";
    }

    Project::Unload();
    fs::remove_all(dir, ec);
}

// One definition file under two names (a symlink beside its target) is read once,
// under the name that sorts first, from disk and through the asset manager alike:
// reading it twice refused every definition in it as defined twice.
TEST(GameContentHostTest, ADefinitionFileLinkedUnderASecondNameIsReadOnce)
{
    namespace fs = std::filesystem;
    const fs::path dir = OloEngine::Tests::TempDir() / "ContentHostLinkedFile";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "Assets", ec);
    ASSERT_FALSE(ec) << ec.message();
    WriteProject(dir, "ContentHostLinkedFile");
    WriteText(dir / "Assets" / "All.olocontent", OneFile()[0].Text.ToView());
    fs::create_symlink(dir / "Assets" / "All.olocontent", dir / "Assets" / "Alias.olocontent", ec);
    if (ec)
        GTEST_SKIP() << "this account cannot create symlinks here (" << ec.message() << "); Linux CI runs it";

    const ProjectStateGuard restoreProject;
    ASSERT_TRUE(Project::Load(dir / "Test.oloproj"));
    {
        GameModuleHost::ScopedModuleForTesting module("ContentHostLinkedFileGame", [](GameModuleRegistry& registry)
                                                      {
                                                          registry.SetContentScheme(std::string(kScheme));
                                                          for (ContentTypeSchema& schema : TestSchemas())
                                                              registry.AddContentType(std::move(schema)); });
        ASSERT_TRUE(module.IsInstalled());

        ASSERT_FALSE(Project::HasAssetManager());
        const Ref<GameContentState> fromDisk = GameModuleHost::GetActiveContent();
        ASSERT_NE(fromDisk->Database, nullptr) << fromDisk->Reason.ToView();
        EXPECT_EQ(fromDisk->Database->GetFingerprint().Value, FingerprintOf(OneFile()));
        EXPECT_EQ(fromDisk->SourceCount, 1u);
        EXPECT_EQ(fromDisk->Database->Find("testgame.gadget.lamp")->SourcePath.ToView(), "Assets/Alias.olocontent")
            << "the name that sorts first";
        EXPECT_EQ(GameModuleHost::GetActiveContent().Raw(), fromDisk.Raw()) << "the key counts the file once too, so nothing is rebuilt";

        auto editorAssets = Ref<EditorAssetManager>::Create();
        editorAssets->Initialize(/*startFileWatcher=*/false);
        Project::SetAssetManager(editorAssets);
        (void)editorAssets->ImportAsset(dir / "Assets" / "All.olocontent");
        (void)editorAssets->ImportAsset(dir / "Assets" / "Alias.olocontent");
        const sizet registered = AssetManager::GetAllAssetsWithType<ContentDefinitionsAsset>().size();
        ASSERT_GE(registered, 1u);
        const Ref<GameContentState> fromAssets = GameModuleHost::GetActiveContent();
        ASSERT_NE(fromAssets->Database, nullptr) << fromAssets->Reason.ToView();
        EXPECT_EQ(fromAssets->Database->GetFingerprint().Value, fromDisk->Database->GetFingerprint().Value);
        EXPECT_EQ(fromAssets->SourceCount, 1u) << registered << " registered name(s), one file";
        if (registered == 2u)
            EXPECT_EQ(fromAssets->Database->Find("testgame.gadget.lamp")->SourcePath.ToView(), "Assets/Alias.olocontent")
                << "both names registered: the one that sorts first, as from disk";
        editorAssets.Reset();
    }

    Project::Unload();
    fs::remove_all(dir, ec);
}
