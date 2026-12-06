// =============================================================================
// FuzzContentDefinitions.cpp
//
// libFuzzer harness for `ContentDatabase::Build` (issue #1843), the loader and
// validator every `.olocontent` definition file goes through, modded content
// included. The bytes go to yaml-cpp unmodified and then through the schema
// checks, reference resolution, cycle detection and fingerprinting, against a
// schema set that uses every field kind. Build must return content or errors for
// any input; it must never crash, hang or read out of bounds.
// =============================================================================

#include "OloEnginePCH.h"
#include "OloEngine/Content/ContentDatabase.h"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace
{
    using namespace OloEngine;

    TArray<ContentTypeSchema> MakeSchemas()
    {
        ContentTypeSchema thing;
        thing.Type = "Thing";
        thing.Version = 1;
        thing.IdPrefix = "fuzz.thing.";
        thing.Fields.Add(ContentFieldSchema::String("Name").Presentation());
        thing.Fields.Add(ContentFieldSchema::Integer("Count").Range(i64{ -1000 }, i64{ 1000 }));
        thing.Fields.Add(ContentFieldSchema::Number("Weight").Range(0.0, 100.0).Optional(ContentValue::MakeNumber(1.0)));
        thing.Fields.Add(ContentFieldSchema::Bool("Flag").Optional(ContentValue::MakeBool(false)));
        thing.Fields.Add(ContentFieldSchema::Vec3("Size").Optional(ContentValue::MakeVec3(1, 1, 1)));
        thing.Fields.Add(ContentFieldSchema::Vec4("Color").Range(0.0, 1.0).Optional(ContentValue::MakeVec4(1, 1, 1, 1)));
        thing.Fields.Add(ContentFieldSchema::Enum("Kind", { "A", "B" }).Optional(ContentValue::MakeEnum("A")));
        thing.Fields.Add(ContentFieldSchema::ReferenceList("Needs", "Node").Optional(ContentValue::MakeReferenceList()));

        ContentTypeSchema node;
        node.Type = "Node";
        node.Version = 1;
        node.IdPrefix = "fuzz.node.";
        node.Fields.Add(ContentFieldSchema::ReferenceList("After", "Node").Acyclic().Optional(ContentValue::MakeReferenceList()));
        // Not acyclic: every Node has a Next (by default the root), so marking it
        // would make every non-empty Node graph a cycle and no seed could pass.
        node.Fields.Add(ContentFieldSchema::Reference("Next", "Node").Optional(ContentValue::MakeReference("fuzz.node.root")));

        TArray<ContentTypeSchema> schemas;
        schemas.Add(thing);
        schemas.Add(node);
        return schemas;
    }
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    // Definition files are text a person edits; 1 MB is far above any of them.
    if (size > 1024 * 1024)
        return 0;

    static const TArray<ContentTypeSchema> s_Schemas = MakeSchemas();
    const std::string_view text(reinterpret_cast<const char*>(data), size);

    // Two files from one input, split at the first form feed, so references and
    // duplicate IDs across files are reached too.
    TArray<ContentSource> sources;
    const auto split = text.find('\f');
    sources.Add({ FString("fuzz/a.olocontent"), FString(text.substr(0, split)) });
    if (split != std::string_view::npos)
        sources.Add({ FString("fuzz/b.olocontent"), FString(text.substr(split + 1)) });

    const auto result = ContentDatabase::Build("fuzz-content", { s_Schemas.GetData(), static_cast<size_t>(s_Schemas.Num()) },
                                               { sources.GetData(), static_cast<size_t>(sources.Num()) });
    if (result.Succeeded())
        (void)result.Database->DescribeCanonicalForm();
    else
        for (const ContentError& error : result.Errors)
            (void)error.Format();
    return 0;
}
