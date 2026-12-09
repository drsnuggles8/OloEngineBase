#pragma once

// The shape of a game's content definitions (issue #1843): which definition types
// exist, which fields each has, their kinds, bounds, defaults and references. A
// game declares its schemas in code; its definitions are data files the engine
// loads, checks against these schemas and fingerprints (ContentDatabase.h).
//
// This is generic engine code: the schemas themselves (KESTREL's buildings, lift
// types, piste rules, tech nodes) belong to the game.
// The rules are in docs/guides/content-definitions.md.

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"

#include <limits>
#include <string_view>

namespace OloEngine
{
    enum class ContentFieldKind : u8
    {
        String,        // UTF-8 text
        Integer,       // signed 64-bit, decimal in the file
        Number,        // finite double
        Bool,          // true / false
        Vec3,          // [x, y, z], finite doubles
        Vec4,          // [x, y, z, w], finite doubles
        Enum,          // one of the field's EnumValues
        Reference,     // the ID of a definition of ReferenceType
        ReferenceList, // a set of IDs of definitions of ReferenceType
    };

    [[nodiscard]] std::string_view ContentFieldKindName(ContentFieldKind kind);

    // One field value. Which members are meaningful depends on Kind; the others
    // stay at their defaults, so two values compare by their meaningful members.
    struct ContentValue
    {
        ContentFieldKind Kind = ContentFieldKind::String;
        bool Bool = false;
        i64 Integer = 0;
        f64 Components[4]{};        // Number: [0]; Vec3: [0..2]; Vec4: [0..3]
        FString Text;               // String, Enum, Reference
        TArray<FString> References; // ReferenceList: sorted, no duplicates

        [[nodiscard]] static ContentValue MakeString(std::string_view text);
        [[nodiscard]] static ContentValue MakeInteger(i64 value);
        [[nodiscard]] static ContentValue MakeNumber(f64 value);
        [[nodiscard]] static ContentValue MakeBool(bool value);
        [[nodiscard]] static ContentValue MakeVec3(f64 x, f64 y, f64 z);
        [[nodiscard]] static ContentValue MakeVec4(f64 x, f64 y, f64 z, f64 w);
        [[nodiscard]] static ContentValue MakeEnum(std::string_view value);
        [[nodiscard]] static ContentValue MakeReference(std::string_view id);
        [[nodiscard]] static ContentValue MakeReferenceList(std::initializer_list<std::string_view> ids = {});
    };

    template<>
    struct TIsTriviallyRelocatable<ContentValue>
    {
        static constexpr bool Value =
            TIsTriviallyRelocatable_V<decltype(ContentValue::Kind)> &&
            TIsTriviallyRelocatable_V<decltype(ContentValue::Bool)> &&
            TIsTriviallyRelocatable_V<decltype(ContentValue::Integer)> &&
            TIsTriviallyRelocatable_V<decltype(ContentValue::Components)> &&
            TIsTriviallyRelocatable_V<decltype(ContentValue::Text)> &&
            TIsTriviallyRelocatable_V<decltype(ContentValue::References)>;
    };

    // One field of a definition type. Build it with the named constructors and
    // the chained modifiers:
    //
    //     ContentFieldSchema::Integer("Cost").Range(i64{ 0 }, i64{ 100'000'000 })
    //     ContentFieldSchema::ReferenceList("Prerequisites", "TechNode").Acyclic().Optional(ContentValue::MakeReferenceList())
    struct ContentFieldSchema
    {
        FString Name;
        ContentFieldKind Kind = ContentFieldKind::String;

        // A required field must be written in every definition. An optional one
        // takes Default when it is left out; the effective definition (and so the
        // fingerprint) is the same either way.
        bool Required = true;
        ContentValue Default;

        // Inclusive bounds. Integer fields use the integer pair; Number, Vec3 and
        // Vec4 fields check every component against the number pair. A range of
        // the other kind is a schema error. Spell integer bounds as i64{ ... }:
        // plain int literals are ambiguous between the two Range overloads.
        i64 IntegerMin = std::numeric_limits<i64>::min();
        i64 IntegerMax = std::numeric_limits<i64>::max();
        // Integer fields can store a finer unit than the file uses. Bounds
        // and defaults are authored in file units.
        i64 IntegerScale = 1;
        f64 NumberMin = std::numeric_limits<f64>::lowest();
        f64 NumberMax = std::numeric_limits<f64>::max();

        // Enum: the allowed values, case-sensitive.
        TArray<FString> EnumValues;

        // Reference, ReferenceList: the definition type the IDs must name.
        FString ReferenceType;

        // Reference, ReferenceList: these edges form a dependency graph that must
        // have no cycle (a tech node's prerequisites).
        bool MustBeAcyclic = false;

        // False for a presentation-only field (a display name, a colour): it is
        // loaded and validated like any other but stays out of the fingerprint,
        // so renaming a label does not make two results incomparable.
        bool AffectsGameplay = true;

        [[nodiscard]] static ContentFieldSchema String(std::string_view name);
        [[nodiscard]] static ContentFieldSchema Integer(std::string_view name);
        [[nodiscard]] static ContentFieldSchema Number(std::string_view name);
        [[nodiscard]] static ContentFieldSchema Bool(std::string_view name);
        [[nodiscard]] static ContentFieldSchema Vec3(std::string_view name);
        [[nodiscard]] static ContentFieldSchema Vec4(std::string_view name);
        [[nodiscard]] static ContentFieldSchema Enum(std::string_view name, std::initializer_list<std::string_view> values);
        [[nodiscard]] static ContentFieldSchema Reference(std::string_view name, std::string_view type);
        [[nodiscard]] static ContentFieldSchema ReferenceList(std::string_view name, std::string_view type);

        ContentFieldSchema& Range(i64 min, i64 max) &;
        ContentFieldSchema&& Range(i64 min, i64 max) &&;
        ContentFieldSchema& Range(f64 min, f64 max) &;
        ContentFieldSchema&& Range(f64 min, f64 max) &&;
        ContentFieldSchema&& ScaleIntegerBy(i64 multiplier) &&;
        ContentFieldSchema& Optional(ContentValue defaultValue) &;
        ContentFieldSchema&& Optional(ContentValue defaultValue) &&;
        ContentFieldSchema& Acyclic() &;
        ContentFieldSchema&& Acyclic() &&;
        ContentFieldSchema& Presentation() &;
        ContentFieldSchema&& Presentation() &&;
    };

    template<>
    struct TIsTriviallyRelocatable<ContentFieldSchema>
    {
        static constexpr bool Value =
            TIsTriviallyRelocatable_V<decltype(ContentFieldSchema::Name)> &&
            TIsTriviallyRelocatable_V<decltype(ContentFieldSchema::Kind)> &&
            TIsTriviallyRelocatable_V<decltype(ContentFieldSchema::Required)> &&
            TIsTriviallyRelocatable_V<decltype(ContentFieldSchema::Default)> &&
            TIsTriviallyRelocatable_V<decltype(ContentFieldSchema::IntegerMin)> &&
            TIsTriviallyRelocatable_V<decltype(ContentFieldSchema::IntegerMax)> &&
            TIsTriviallyRelocatable_V<decltype(ContentFieldSchema::IntegerScale)> &&
            TIsTriviallyRelocatable_V<decltype(ContentFieldSchema::NumberMin)> &&
            TIsTriviallyRelocatable_V<decltype(ContentFieldSchema::NumberMax)> &&
            TIsTriviallyRelocatable_V<decltype(ContentFieldSchema::EnumValues)> &&
            TIsTriviallyRelocatable_V<decltype(ContentFieldSchema::ReferenceType)> &&
            TIsTriviallyRelocatable_V<decltype(ContentFieldSchema::MustBeAcyclic)> &&
            TIsTriviallyRelocatable_V<decltype(ContentFieldSchema::AffectsGameplay)>;
    };

    // One definition type. Every definition of it carries `Type: <Type>`, an `Id`
    // starting with IdPrefix, and `SchemaVersion: <Version>`.
    struct ContentTypeSchema
    {
        FString Type;
        // The schema version this build reads. A file written for another version
        // is refused with a message naming both; migration between versions is
        // not supported yet (KESTREL EXP-16).
        u32 Version = 1;
        // Every ID of this type starts with it ("kestrel.building."), so an ID
        // says what it names wherever it is recorded.
        FString IdPrefix;
        TArray<ContentFieldSchema> Fields;

        [[nodiscard]] const ContentFieldSchema* FindField(std::string_view name) const;
        [[nodiscard]] i32 FindFieldIndex(std::string_view name) const;
    };

    template<>
    struct TIsTriviallyRelocatable<ContentTypeSchema>
    {
        static constexpr bool Value =
            TIsTriviallyRelocatable_V<decltype(ContentTypeSchema::Type)> &&
            TIsTriviallyRelocatable_V<decltype(ContentTypeSchema::Version)> &&
            TIsTriviallyRelocatable_V<decltype(ContentTypeSchema::IdPrefix)> &&
            TIsTriviallyRelocatable_V<decltype(ContentTypeSchema::Fields)>;
    };

    // The definition keys every type reserves; no field may use them.
    inline constexpr std::string_view kContentTypeKey = "Type";
    inline constexpr std::string_view kContentIdKey = "Id";
    inline constexpr std::string_view kContentSchemaVersionKey = "SchemaVersion";

    // Whether `id` is a well-formed content ID: dot-separated segments of
    // [a-z0-9_], each starting with a letter, at least two segments, at most 128
    // bytes. IDs are case-sensitive and never derived from a file name.
    [[nodiscard]] bool IsValidContentId(std::string_view id);
} // namespace OloEngine
