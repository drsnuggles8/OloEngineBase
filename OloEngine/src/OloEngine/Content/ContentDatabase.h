#pragma once

// A validated, fingerprinted set of content definitions (issue #1843).
//
// Build() reads definition files (YAML text plus the path to name in messages),
// checks every definition against the game's schemas (ContentSchema.h), resolves
// references across files and computes one fingerprint of the effective content.
// It is all or nothing: one error and there is no database, only the list of
// errors, each naming the file, line, definition and field. A game never runs on
// half its content.
//
// The fingerprint is a pure function of the effective definitions: defaults
// applied, references sorted, presentation-only fields left out. Which file a
// definition sits in, the order files are given in, the order definitions and keys
// are written in, comments and number spelling (1e3 vs 1000.0) do not reach it.
// The canonical serialization it hashes is written down in
// docs/guides/content-definitions.md#the-fingerprint; a change to either changes
// both and bumps kContentFingerprintVersion.

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Content/ContentSchema.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Hash.h"
#include "OloEngine/Core/Ref.h"

#include <glm/glm.hpp>

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

namespace OloEngine
{
    inline constexpr u32 kContentFingerprintVersion = 1;

    // Stable command handle. A database refuses distinct IDs with the same hash.
    struct ContentRef
    {
        u64 Value = 0;

        [[nodiscard]] static constexpr ContentRef FromId(std::string_view id) noexcept
        {
            return { Hash::FNV1a64(id) };
        }

        [[nodiscard]] bool operator==(const ContentRef&) const = default;
    };

    // One definition file's text. Path is what messages call it (project-relative
    // for an asset); it never reaches the fingerprint.
    struct ContentSource
    {
        FString Path;
        FString Text;
    };

    template<>
    struct TIsTriviallyRelocatable<ContentSource>
    {
        static constexpr bool Value =
            TIsTriviallyRelocatable_V<decltype(ContentSource::Path)> &&
            TIsTriviallyRelocatable_V<decltype(ContentSource::Text)>;
    };

    // One reason the content was refused.
    struct ContentError
    {
        FString File;         // the source's Path; "<schema>" for a schema mistake in code
        i32 Line = 0;         // 1-based; 0 when the error has no single place in the file
        FString DefinitionId; // empty when the definition has no usable ID yet
        FString Field;        // e.g. "Cost", "Size[2]", "Prerequisites"; empty for the whole definition
        FString Message;

        // "<file>:<line>: <id>.<field>: <message>", leaving out the parts that are empty.
        [[nodiscard]] std::string Format() const;
    };

    template<>
    struct TIsTriviallyRelocatable<ContentError>
    {
        static constexpr bool Value =
            TIsTriviallyRelocatable_V<decltype(ContentError::File)> &&
            TIsTriviallyRelocatable_V<decltype(ContentError::Line)> &&
            TIsTriviallyRelocatable_V<decltype(ContentError::DefinitionId)> &&
            TIsTriviallyRelocatable_V<decltype(ContentError::Field)> &&
            TIsTriviallyRelocatable_V<decltype(ContentError::Message)>;
    };

    // What a save, trace, experiment or feedback report records to name the
    // content that produced it. Two fingerprints are the same content only with
    // the same scheme, version and value.
    struct ContentFingerprint
    {
        FString Scheme; // the game's content scheme, e.g. "kestrel-content"
        u32 Version = kContentFingerprintVersion;
        u64 Value = 0;
        u32 DefinitionCount = 0;

        // "kestrel-content-v1:0123456789abcdef", the form logs and reports print
        // (the same shape as GameStateDigest::ToString).
        [[nodiscard]] std::string ToString() const;

        [[nodiscard]] bool operator==(const ContentFingerprint&) const = default;
    };

    // One effective definition: every field of its type present, defaults applied.
    // The database hands out const references only.
    struct ContentDefinition
    {
        FString Type;
        FString Id;
        u32 SchemaVersion = 0;
        // The file it came from, for messages; not part of its identity.
        FString SourcePath;
        // One per field, in the order of the type's schema fields.
        TArray<ContentValue> Values;
        // The type's schema, owned by the database.
        const ContentTypeSchema* Schema = nullptr;

        // nullptr when the type has no such field.
        [[nodiscard]] const ContentValue* FindValue(std::string_view field) const;

        // Typed reads; empty when the field does not exist or is another kind.
        [[nodiscard]] std::optional<std::string_view> GetString(std::string_view field) const; // String, Enum, Reference
        [[nodiscard]] std::optional<i64> GetInteger(std::string_view field) const;
        [[nodiscard]] std::optional<f64> GetNumber(std::string_view field) const;
        [[nodiscard]] std::optional<bool> GetBool(std::string_view field) const;
        [[nodiscard]] std::optional<glm::dvec3> GetVec3(std::string_view field) const;
        [[nodiscard]] std::optional<glm::dvec4> GetVec4(std::string_view field) const;
        [[nodiscard]] std::span<const FString> GetReferences(std::string_view field) const; // ReferenceList
    };

    template<>
    struct TIsTriviallyRelocatable<ContentDefinition>
    {
        static constexpr bool Value =
            TIsTriviallyRelocatable_V<decltype(ContentDefinition::Type)> &&
            TIsTriviallyRelocatable_V<decltype(ContentDefinition::Id)> &&
            TIsTriviallyRelocatable_V<decltype(ContentDefinition::SchemaVersion)> &&
            TIsTriviallyRelocatable_V<decltype(ContentDefinition::SourcePath)> &&
            TIsTriviallyRelocatable_V<decltype(ContentDefinition::Values)> &&
            TIsTriviallyRelocatable_V<decltype(ContentDefinition::Schema)>;
    };

    class ContentDatabase : public RefCounted
    {
      public:
        struct BuildResult
        {
            Ref<ContentDatabase> Database; // null when Errors is not empty
            TArray<ContentError> Errors;   // sorted by file, line, ID, field

            [[nodiscard]] bool Succeeded() const
            {
                return Database != nullptr;
            }
        };

        // `scheme` names the game's content scheme in the fingerprint. The schemas
        // are copied; the sources are only read during the call.
        [[nodiscard]] static BuildResult Build(std::string_view scheme, std::span<const ContentTypeSchema> schemas,
                                               std::span<const ContentSource> sources);

        // nullptr when no definition has that ID.
        [[nodiscard]] const ContentDefinition* Find(std::string_view id) const;
        [[nodiscard]] const ContentDefinition* Find(ContentRef ref) const;

        // Every definition of `type`, by ID ascending (byte order); empty for an
        // unknown type.
        [[nodiscard]] TArray<const ContentDefinition*> GetDefinitions(std::string_view type) const;

        // Every definition, by ID ascending.
        [[nodiscard]] std::span<const ContentDefinition> GetAllDefinitions() const
        {
            return { m_Definitions.GetData(), static_cast<sizet>(m_Definitions.Num()) };
        }

        [[nodiscard]] std::span<const ContentTypeSchema> GetSchemas() const
        {
            return { m_Schemas.GetData(), static_cast<sizet>(m_Schemas.Num()) };
        }

        [[nodiscard]] const ContentFingerprint& GetFingerprint() const
        {
            return m_Fingerprint;
        }

        // The canonical serialization the fingerprint hashes, as readable text: one
        // line per hashed value. For diffing two contents that fingerprint
        // differently; never parsed back.
        [[nodiscard]] std::string DescribeCanonicalForm() const;

      private:
        friend struct ContentDatabaseBuilder;

        TArray<ContentTypeSchema> m_Schemas;     // by type name
        TArray<ContentDefinition> m_Definitions; // by ID
        std::unordered_map<std::string, i32> m_IndexById;
        std::unordered_map<u64, i32> m_IndexByRef;
        ContentFingerprint m_Fingerprint;
    };
} // namespace OloEngine
