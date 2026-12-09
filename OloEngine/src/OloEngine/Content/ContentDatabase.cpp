#include "OloEnginePCH.h"
#include "OloEngine/Content/ContentDatabase.h"

#include "OloEngine/Core/CanonicalHasher.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>
#include <ranges>
#include <tuple>
#include <unordered_set>
#include <vector>

namespace OloEngine
{
    // ── ContentSchema.h ─────────────────────────────────────────────────────

    std::string_view ContentFieldKindName(ContentFieldKind kind)
    {
        switch (kind)
        {
            case ContentFieldKind::String:
                return "String";
            case ContentFieldKind::Integer:
                return "Integer";
            case ContentFieldKind::Number:
                return "Number";
            case ContentFieldKind::Bool:
                return "Bool";
            case ContentFieldKind::Vec3:
                return "Vec3";
            case ContentFieldKind::Vec4:
                return "Vec4";
            case ContentFieldKind::Enum:
                return "Enum";
            case ContentFieldKind::Reference:
                return "Reference";
            case ContentFieldKind::ReferenceList:
                return "ReferenceList";
        }
        return "Unknown";
    }

    namespace
    {
        // FString orders with operator< but is not std::totally_ordered, so the
        // ranges algorithms take its view instead.
        void SortStrings(TArray<FString>& strings)
        {
            std::ranges::sort(std::span<FString>(strings.GetData(), static_cast<sizet>(strings.Num())), {}, &FString::ToView);
        }
    } // namespace

    ContentValue ContentValue::MakeString(std::string_view text)
    {
        ContentValue value;
        value.Kind = ContentFieldKind::String;
        value.Text = FString(text);
        return value;
    }

    ContentValue ContentValue::MakeInteger(i64 integer)
    {
        ContentValue value;
        value.Kind = ContentFieldKind::Integer;
        value.Integer = integer;
        return value;
    }

    ContentValue ContentValue::MakeNumber(f64 number)
    {
        ContentValue value;
        value.Kind = ContentFieldKind::Number;
        value.Components[0] = number;
        return value;
    }

    ContentValue ContentValue::MakeBool(bool flag)
    {
        ContentValue value;
        value.Kind = ContentFieldKind::Bool;
        value.Bool = flag;
        return value;
    }

    ContentValue ContentValue::MakeVec3(f64 x, f64 y, f64 z)
    {
        ContentValue value;
        value.Kind = ContentFieldKind::Vec3;
        value.Components[0] = x;
        value.Components[1] = y;
        value.Components[2] = z;
        return value;
    }

    ContentValue ContentValue::MakeVec4(f64 x, f64 y, f64 z, f64 w)
    {
        ContentValue value;
        value.Kind = ContentFieldKind::Vec4;
        value.Components[0] = x;
        value.Components[1] = y;
        value.Components[2] = z;
        value.Components[3] = w;
        return value;
    }

    ContentValue ContentValue::MakeEnum(std::string_view text)
    {
        ContentValue value = MakeString(text);
        value.Kind = ContentFieldKind::Enum;
        return value;
    }

    ContentValue ContentValue::MakeReference(std::string_view id)
    {
        ContentValue value = MakeString(id);
        value.Kind = ContentFieldKind::Reference;
        return value;
    }

    ContentValue ContentValue::MakeReferenceList(std::initializer_list<std::string_view> ids)
    {
        ContentValue value;
        value.Kind = ContentFieldKind::ReferenceList;
        for (const std::string_view id : ids)
            value.References.Add(FString(id));
        SortStrings(value.References);
        return value;
    }

    namespace
    {
        ContentFieldSchema MakeField(std::string_view name, ContentFieldKind kind)
        {
            ContentFieldSchema field;
            field.Name = FString(name);
            field.Kind = kind;
            field.Default.Kind = kind;
            return field;
        }
    } // namespace

    ContentFieldSchema ContentFieldSchema::String(std::string_view name)
    {
        return MakeField(name, ContentFieldKind::String);
    }
    ContentFieldSchema ContentFieldSchema::Integer(std::string_view name)
    {
        return MakeField(name, ContentFieldKind::Integer);
    }
    ContentFieldSchema ContentFieldSchema::Number(std::string_view name)
    {
        return MakeField(name, ContentFieldKind::Number);
    }
    ContentFieldSchema ContentFieldSchema::Bool(std::string_view name)
    {
        return MakeField(name, ContentFieldKind::Bool);
    }
    ContentFieldSchema ContentFieldSchema::Vec3(std::string_view name)
    {
        return MakeField(name, ContentFieldKind::Vec3);
    }
    ContentFieldSchema ContentFieldSchema::Vec4(std::string_view name)
    {
        return MakeField(name, ContentFieldKind::Vec4);
    }
    ContentFieldSchema ContentFieldSchema::Enum(std::string_view name, std::initializer_list<std::string_view> values)
    {
        ContentFieldSchema field = MakeField(name, ContentFieldKind::Enum);
        for (const std::string_view value : values)
            field.EnumValues.Add(FString(value));
        return field;
    }
    ContentFieldSchema ContentFieldSchema::Reference(std::string_view name, std::string_view type)
    {
        ContentFieldSchema field = MakeField(name, ContentFieldKind::Reference);
        field.ReferenceType = FString(type);
        return field;
    }
    ContentFieldSchema ContentFieldSchema::ReferenceList(std::string_view name, std::string_view type)
    {
        ContentFieldSchema field = MakeField(name, ContentFieldKind::ReferenceList);
        field.ReferenceType = FString(type);
        return field;
    }

    ContentFieldSchema& ContentFieldSchema::Range(i64 min, i64 max) &
    {
        IntegerMin = min;
        IntegerMax = max;
        return *this;
    }
    ContentFieldSchema&& ContentFieldSchema::Range(i64 min, i64 max) &&
    {
        return std::move(Range(min, max));
    }
    ContentFieldSchema& ContentFieldSchema::Range(f64 min, f64 max) &
    {
        NumberMin = min;
        NumberMax = max;
        return *this;
    }
    ContentFieldSchema&& ContentFieldSchema::Range(f64 min, f64 max) &&
    {
        return std::move(Range(min, max));
    }

    ContentFieldSchema&& ContentFieldSchema::ScaleIntegerBy(i64 multiplier) &&
    {
        IntegerScale = multiplier;
        return std::move(*this);
    }
    ContentFieldSchema& ContentFieldSchema::Optional(ContentValue defaultValue) &
    {
        Required = false;
        Default = std::move(defaultValue);
        return *this;
    }
    ContentFieldSchema&& ContentFieldSchema::Optional(ContentValue defaultValue) &&
    {
        return std::move(Optional(std::move(defaultValue)));
    }
    ContentFieldSchema& ContentFieldSchema::Acyclic() &
    {
        MustBeAcyclic = true;
        return *this;
    }
    ContentFieldSchema&& ContentFieldSchema::Acyclic() &&
    {
        return std::move(Acyclic());
    }
    ContentFieldSchema& ContentFieldSchema::Presentation() &
    {
        AffectsGameplay = false;
        return *this;
    }
    ContentFieldSchema&& ContentFieldSchema::Presentation() &&
    {
        return std::move(Presentation());
    }

    const ContentFieldSchema* ContentTypeSchema::FindField(std::string_view name) const
    {
        const i32 index = FindFieldIndex(name);
        return index >= 0 ? &Fields[index] : nullptr;
    }

    i32 ContentTypeSchema::FindFieldIndex(std::string_view name) const
    {
        for (i32 i = 0; i < Fields.Num(); ++i)
        {
            if (Fields[i].Name.ToView() == name)
                return i;
        }
        return -1;
    }

    bool IsValidContentId(std::string_view id)
    {
        if (id.empty() || id.size() > 128)
            return false;
        sizet segments = 0;
        bool atSegmentStart = true;
        for (const char c : id)
        {
            if (c == '.')
            {
                if (atSegmentStart)
                    return false; // empty segment
                atSegmentStart = true;
                continue;
            }
            const bool lower = c >= 'a' && c <= 'z';
            const bool digit = c >= '0' && c <= '9';
            if (atSegmentStart)
            {
                if (!lower)
                    return false;
                ++segments;
                atSegmentStart = false;
            }
            else if (!lower && !digit && c != '_')
            {
                return false;
            }
        }
        return !atSegmentStart && segments >= 2;
    }

    // ── ContentError, ContentFingerprint ────────────────────────────────────

    std::string ContentError::Format() const
    {
        std::string text(File.ToView());
        if (Line > 0)
            text += std::format(":{}", Line);
        text += ": ";
        if (!DefinitionId.IsEmpty() || !Field.IsEmpty())
        {
            text += DefinitionId.IsEmpty() ? std::string("<definition>") : DefinitionId.ToStdString();
            if (!Field.IsEmpty())
            {
                text += '.';
                text += Field.ToView();
            }
            text += ": ";
        }
        text += Message.ToView();
        return text;
    }

    std::string ContentFingerprint::ToString() const
    {
        return std::format("{}-v{}:{:016x}", Scheme.ToView(), Version, Value);
    }

    // ── ContentDefinition ───────────────────────────────────────────────────

    const ContentValue* ContentDefinition::FindValue(std::string_view field) const
    {
        if (!Schema)
            return nullptr;
        const i32 index = Schema->FindFieldIndex(field);
        return index >= 0 && index < Values.Num() ? &Values[index] : nullptr;
    }

    std::optional<std::string_view> ContentDefinition::GetString(std::string_view field) const
    {
        const ContentValue* value = FindValue(field);
        if (!value || (value->Kind != ContentFieldKind::String && value->Kind != ContentFieldKind::Enum &&
                       value->Kind != ContentFieldKind::Reference))
            return std::nullopt;
        return value->Text.ToView();
    }

    std::optional<i64> ContentDefinition::GetInteger(std::string_view field) const
    {
        const ContentValue* value = FindValue(field);
        if (!value || value->Kind != ContentFieldKind::Integer)
            return std::nullopt;
        return value->Integer;
    }

    std::optional<f64> ContentDefinition::GetNumber(std::string_view field) const
    {
        const ContentValue* value = FindValue(field);
        if (!value || value->Kind != ContentFieldKind::Number)
            return std::nullopt;
        return value->Components[0];
    }

    std::optional<bool> ContentDefinition::GetBool(std::string_view field) const
    {
        const ContentValue* value = FindValue(field);
        if (!value || value->Kind != ContentFieldKind::Bool)
            return std::nullopt;
        return value->Bool;
    }

    std::optional<glm::dvec3> ContentDefinition::GetVec3(std::string_view field) const
    {
        const ContentValue* value = FindValue(field);
        if (!value || value->Kind != ContentFieldKind::Vec3)
            return std::nullopt;
        return glm::dvec3(value->Components[0], value->Components[1], value->Components[2]);
    }

    std::optional<glm::dvec4> ContentDefinition::GetVec4(std::string_view field) const
    {
        const ContentValue* value = FindValue(field);
        if (!value || value->Kind != ContentFieldKind::Vec4)
            return std::nullopt;
        return glm::dvec4(value->Components[0], value->Components[1], value->Components[2], value->Components[3]);
    }

    std::span<const FString> ContentDefinition::GetReferences(std::string_view field) const
    {
        const ContentValue* value = FindValue(field);
        if (!value || value->Kind != ContentFieldKind::ReferenceList)
            return {};
        return { value->References.GetData(), static_cast<sizet>(value->References.Num()) };
    }

    // ── Building ────────────────────────────────────────────────────────────

    namespace
    {
        constexpr std::string_view kSchemaFile = "<schema>";
        constexpr std::string_view kDefinitionsKey = "Definitions";

        i32 LineOf(const YAML::Node& node)
        {
            const YAML::Mark mark = node.Mark();
            return mark.line >= 0 ? mark.line + 1 : 0;
        }

        template<typename T>
        std::span<T> AsSpan(TArray<T>& array)
        {
            return { array.GetData(), static_cast<sizet>(array.Num()) };
        }

        template<typename T>
        std::span<const T> AsSpan(const TArray<T>& array)
        {
            return { array.GetData(), static_cast<sizet>(array.Num()) };
        }

        // Strict scalar readers. yaml-cpp's own as<T>() accepts more spellings
        // than a definition file should (yes/no for bools, trailing junk for some
        // numbers), so the scalar text is parsed here instead.
        std::optional<i64> ParseInteger(std::string_view text)
        {
            i64 value = 0;
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, 10);
            if (error != std::errc{} || end != text.data() + text.size())
                return std::nullopt;
            return value;
        }

        std::optional<f64> ParseNumber(std::string_view text)
        {
            f64 value = 0.0;
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, std::chars_format::general);
            if (error != std::errc{} || end != text.data() + text.size() || !std::isfinite(value))
                return std::nullopt;
            return value;
        }

        std::string DescribeScalar(const YAML::Node& node)
        {
            if (node.IsScalar())
                return std::format("'{}'", node.Scalar());
            if (node.IsSequence())
                return "a list";
            if (node.IsMap())
                return "a map";
            return "nothing";
        }

        // Checks a value against its field's bounds and allowed values. Used for
        // parsed values and for schema defaults alike. Empty when it holds.
        std::optional<std::string> CheckValue(const ContentFieldSchema& field, const ContentValue& value, i32* outComponent)
        {
            if (outComponent)
                *outComponent = -1;
            if (value.Kind != field.Kind)
                return std::format("is a {}, the field is a {}", ContentFieldKindName(value.Kind), ContentFieldKindName(field.Kind));

            switch (field.Kind)
            {
                case ContentFieldKind::String:
                    if (value.Text.IsEmpty())
                        return std::string("is empty");
                    break;
                case ContentFieldKind::Integer:
                    if (value.Integer < field.IntegerMin || value.Integer > field.IntegerMax)
                        return std::format("is {}, outside the allowed range [{}, {}]", value.Integer, field.IntegerMin, field.IntegerMax);
                    break;
                case ContentFieldKind::Number:
                case ContentFieldKind::Vec3:
                case ContentFieldKind::Vec4:
                {
                    const i32 count = field.Kind == ContentFieldKind::Number ? 1 : (field.Kind == ContentFieldKind::Vec3 ? 3 : 4);
                    for (i32 i = 0; i < count; ++i)
                    {
                        const f64 component = value.Components[i];
                        if (!std::isfinite(component) || component < field.NumberMin || component > field.NumberMax)
                        {
                            if (outComponent && field.Kind != ContentFieldKind::Number)
                                *outComponent = i;
                            return std::format("is {}, outside the allowed range [{}, {}]", component, field.NumberMin, field.NumberMax);
                        }
                    }
                    break;
                }
                case ContentFieldKind::Enum:
                {
                    const bool allowed = std::ranges::any_of(AsSpan(field.EnumValues), [&](const FString& option)
                                                             { return option == value.Text; });
                    if (!allowed)
                    {
                        std::string options;
                        for (const FString& option : field.EnumValues)
                            options += std::format("{}{}", options.empty() ? "" : ", ", option.ToView());
                        return std::format("is '{}', not one of: {}", value.Text.ToView(), options);
                    }
                    break;
                }
                case ContentFieldKind::Reference:
                    if (!IsValidContentId(value.Text.ToView()))
                        return std::format("'{}' is not a valid content ID", value.Text.ToView());
                    break;
                case ContentFieldKind::ReferenceList:
                    for (i32 i = 0; i < value.References.Num(); ++i)
                    {
                        if (!IsValidContentId(value.References[i].ToView()))
                            return std::format("'{}' is not a valid content ID", value.References[i].ToView());
                        if (i > 0 && value.References[i] == value.References[i - 1])
                            return std::format("lists '{}' more than once", value.References[i].ToView());
                    }
                    break;
                case ContentFieldKind::Bool:
                    break;
            }
            return std::nullopt;
        }
    } // namespace

    // A parsed definition and where its parts were written, for the cross-file
    // checks that run after every file is read.
    struct ContentParsedDefinition
    {
        ContentDefinition Definition;
        i32 SchemaIndex = -1;
        i32 Line = 0;
        TArray<i32> FieldLines; // per schema field; the definition's line for a default
        TArray<bool> FieldOk;   // per schema field: false when its value was refused
    };

    template<>
    struct TIsTriviallyRelocatable<ContentParsedDefinition>
    {
        static constexpr bool Value =
            TIsTriviallyRelocatable_V<decltype(ContentParsedDefinition::Definition)> &&
            TIsTriviallyRelocatable_V<decltype(ContentParsedDefinition::SchemaIndex)> &&
            TIsTriviallyRelocatable_V<decltype(ContentParsedDefinition::Line)> &&
            TIsTriviallyRelocatable_V<decltype(ContentParsedDefinition::FieldLines)> &&
            TIsTriviallyRelocatable_V<decltype(ContentParsedDefinition::FieldOk)>;
    };

    struct ContentDatabaseBuilder
    {
        struct Edge
        {
            i32 Target = -1;
            i32 FieldIndex = -1;
        };

        using Parsed = ContentParsedDefinition;

        std::string_view Scheme;
        Ref<ContentDatabase> Database = Ref<ContentDatabase>::Create();
        TArray<ContentError> Errors;
        TArray<Parsed> Definitions;
        std::unordered_map<std::string, i32> SchemaByType;

        void Error(std::string_view file, i32 line, std::string_view id, std::string_view field, std::string message)
        {
            ContentError error;
            error.File = FString(file);
            error.Line = line;
            error.DefinitionId = FString(id);
            error.Field = FString(field);
            error.Message = FString(message);
            Errors.Add(std::move(error));
        }

        // ── Schemas (a mistake in the game's code, reported like content) ──
        void AddSchemas(std::span<const ContentTypeSchema> schemas)
        {
            for (const ContentTypeSchema& schema : schemas)
                Database->m_Schemas.Add(schema);
            std::ranges::sort(AsSpan(Database->m_Schemas), {}, [](const ContentTypeSchema& s)
                              { return s.Type.ToView(); });

            for (i32 i = 0; i < Database->m_Schemas.Num(); ++i)
            {
                const ContentTypeSchema& schema = Database->m_Schemas[i];
                const std::string type = schema.Type.ToStdString();
                if (type.empty())
                {
                    Error(kSchemaFile, 0, {}, {}, "a definition type has no name");
                    continue;
                }
                if (!SchemaByType.emplace(type, i).second)
                    Error(kSchemaFile, 0, {}, {}, std::format("definition type '{}' is declared twice", type));
            }

            for (const ContentTypeSchema& schema : Database->m_Schemas)
                CheckSchema(schema);
        }

        void CheckSchema(const ContentTypeSchema& schema)
        {
            const std::string type = schema.Type.ToStdString();
            const std::string_view prefix = schema.IdPrefix.ToView();
            if (prefix.empty() || prefix.back() != '.' || !IsValidContentId(prefix.substr(0, prefix.size() - 1)))
                Error(kSchemaFile, 0, {}, {}, std::format("type '{}' has ID prefix '{}', which must be a valid content ID followed by '.'", type, prefix));
            if (schema.Version == 0)
                Error(kSchemaFile, 0, {}, {}, std::format("type '{}' has schema version 0; versions start at 1", type));

            for (i32 i = 0; i < schema.Fields.Num(); ++i)
            {
                const ContentFieldSchema& field = schema.Fields[i];
                const std::string_view name = field.Name.ToView();
                const std::string where = std::format("type '{}', field '{}'", type, name);
                if (name.empty())
                    Error(kSchemaFile, 0, {}, {}, std::format("type '{}' has a field with no name", type));
                if (name == kContentTypeKey || name == kContentIdKey || name == kContentSchemaVersionKey)
                    Error(kSchemaFile, 0, {}, {}, std::format("{}: the name is reserved", where));
                if (schema.FindFieldIndex(name) != i)
                    Error(kSchemaFile, 0, {}, {}, std::format("{}: declared twice", where));
                if (field.IntegerMin > field.IntegerMax || !(field.NumberMin <= field.NumberMax))
                    Error(kSchemaFile, 0, {}, {}, std::format("{}: its range is empty", where));
                // A range of the other kind would be stored and never checked.
                const bool numeric = field.Kind == ContentFieldKind::Number || field.Kind == ContentFieldKind::Vec3 ||
                                     field.Kind == ContentFieldKind::Vec4;
                const bool hasIntegerRange = field.IntegerMin != std::numeric_limits<i64>::min() ||
                                             field.IntegerMax != std::numeric_limits<i64>::max();
                const bool hasNumberRange = std::bit_cast<u64>(field.NumberMin) != std::bit_cast<u64>(std::numeric_limits<f64>::lowest()) ||
                                            std::bit_cast<u64>(field.NumberMax) != std::bit_cast<u64>(std::numeric_limits<f64>::max());
                if (hasIntegerRange && field.Kind != ContentFieldKind::Integer)
                    Error(kSchemaFile, 0, {}, {}, std::format("{}: an integer range on a {} field is never checked; use Range(f64, f64)", where, ContentFieldKindName(field.Kind)));
                if (field.IntegerScale != 1 &&
                    (field.Kind != ContentFieldKind::Integer || field.IntegerScale <= 0 ||
                     field.IntegerMin < std::numeric_limits<i64>::min() / field.IntegerScale ||
                     field.IntegerMax > std::numeric_limits<i64>::max() / field.IntegerScale))
                    Error(kSchemaFile, 0, {}, {}, std::format("{}: integer scale requires an integer field, a positive multiplier and bounds that fit after scaling", where));
                if (hasNumberRange && !numeric)
                    Error(kSchemaFile, 0, {}, {}, std::format("{}: a number range on a {} field is never checked{}", where, ContentFieldKindName(field.Kind), field.Kind == ContentFieldKind::Integer ? "; use Range(i64, i64)" : ""));
                if (field.Kind == ContentFieldKind::Enum && field.EnumValues.IsEmpty())
                    Error(kSchemaFile, 0, {}, {}, std::format("{}: an enum with no values", where));
                const bool isReference = field.Kind == ContentFieldKind::Reference || field.Kind == ContentFieldKind::ReferenceList;
                if (isReference && !SchemaByType.contains(field.ReferenceType.ToStdString()))
                    Error(kSchemaFile, 0, {}, {}, std::format("{}: references unknown type '{}'", where, field.ReferenceType.ToView()));
                if (!isReference && field.MustBeAcyclic)
                    Error(kSchemaFile, 0, {}, {}, std::format("{}: only references can be acyclic", where));
                if (!field.Required)
                {
                    if (const auto problem = CheckValue(field, field.Default, nullptr))
                        Error(kSchemaFile, 0, {}, {}, std::format("{}: its default {}", where, *problem));
                }
            }
        }

        // ── Files ───────────────────────────────────────────────────────────
        void ParseSource(const ContentSource& source)
        {
            const std::string_view path = source.Path.ToView();
            YAML::Node root;
            try
            {
                // Every document, not only the first: YAML::Load would drop a
                // second document after `---` without a word.
                std::vector<YAML::Node> documents = YAML::LoadAll(source.Text.ToStdString());
                if (documents.size() > 1)
                {
                    Error(path, LineOf(documents[1]), {}, {},
                          std::format("holds {} YAML documents; a definition file is one document with a '{}' list", documents.size(), kDefinitionsKey));
                    return;
                }
                if (!documents.empty())
                    root = documents[0];
            }
            catch (const YAML::Exception& e)
            {
                Error(path, e.mark.line >= 0 ? e.mark.line + 1 : 0, {}, {}, std::format("not valid YAML: {}", e.msg));
                return;
            }

            if (!root.IsMap())
            {
                Error(path, LineOf(root), {}, {}, std::format("the file must be a map with a '{}' list", kDefinitionsKey));
                return;
            }
            YAML::Node definitions;
            if (!CheckKeys(path, root, {}, std::format("is not a top-level key of a definition file (the only one is '{}')", kDefinitionsKey),
                           [&](std::string_view key, const YAML::Node& value)
                           {
                               if (key != kDefinitionsKey)
                                   return false;
                               definitions = value;
                               return true; }))
                return;
            if (!definitions || !definitions.IsSequence())
            {
                Error(path, LineOf(root), {}, {}, std::format("the file must have a '{}' list", kDefinitionsKey));
                return;
            }
            i32 index = 0;
            for (const YAML::Node& entry : definitions)
                ParseDefinition(path, entry, index++);
        }

        // Walks a map's keys: a duplicate key is an error (yaml-cpp would keep one
        // silently), and `accept` says whether a key is known. False when any key
        // was refused.
        template<typename Accept>
        bool CheckKeys(std::string_view path, const YAML::Node& map, std::string_view id, std::string_view refusal, Accept&& accept)
        {
            bool ok = true;
            std::unordered_set<std::string> seen;
            for (auto it = map.begin(); it != map.end(); ++it)
            {
                const std::string key = it->first.IsScalar() ? it->first.Scalar() : std::string();
                if (key.empty())
                {
                    Error(path, LineOf(it->first), id, {}, "a key must be a plain name");
                    ok = false;
                    continue;
                }
                if (!seen.insert(key).second)
                {
                    Error(path, LineOf(it->first), id, key, "is written twice");
                    ok = false;
                    continue;
                }
                if (!accept(std::string_view(key), it->second))
                {
                    Error(path, LineOf(it->first), id, key, std::string(refusal));
                    ok = false;
                }
            }
            return ok;
        }

        void ParseDefinition(std::string_view path, const YAML::Node& node, i32 index)
        {
            const std::string placeholder = std::format("{}[{}]", kDefinitionsKey, index);
            if (!node.IsMap())
            {
                Error(path, LineOf(node), placeholder, {}, "a definition must be a map");
                return;
            }

            // The reserved keys first, so the messages for the fields can name the ID.
            const YAML::Node typeNode = node[std::string(kContentTypeKey)];
            const YAML::Node idNode = node[std::string(kContentIdKey)];
            const YAML::Node versionNode = node[std::string(kContentSchemaVersionKey)];

            std::string id = placeholder;
            bool idOk = false;
            if (!idNode || !idNode.IsScalar())
                Error(path, LineOf(node), placeholder, kContentIdKey, "is missing; every definition needs a stable ID");
            else if (!IsValidContentId(idNode.Scalar()))
                Error(path, LineOf(idNode), placeholder, kContentIdKey,
                      std::format("'{}' is not a valid content ID (dot-separated lowercase segments of a-z, 0-9 and _)", idNode.Scalar()));
            else
            {
                id = idNode.Scalar();
                idOk = true;
            }

            if (!typeNode || !typeNode.IsScalar())
            {
                Error(path, LineOf(node), id, kContentTypeKey, "is missing");
                return;
            }
            const auto schemaIt = SchemaByType.find(typeNode.Scalar());
            if (schemaIt == SchemaByType.end())
            {
                std::string known;
                for (const ContentTypeSchema& schema : Database->m_Schemas)
                    known += std::format("{}{}", known.empty() ? "" : ", ", schema.Type.ToView());
                Error(path, LineOf(typeNode), id, kContentTypeKey, std::format("'{}' is not a definition type (known: {})", typeNode.Scalar(), known));
                return;
            }
            const i32 schemaIndex = schemaIt->second;
            const ContentTypeSchema& schema = Database->m_Schemas[schemaIndex];

            if (idOk && !id.starts_with(schema.IdPrefix.ToView()))
            {
                // Reported, and the definition is kept: the ID is well formed, so
                // references to it still resolve instead of reading as dangling.
                Error(path, LineOf(idNode), id, kContentIdKey,
                      std::format("a {} ID must start with '{}'", schema.Type.ToView(), schema.IdPrefix.ToView()));
            }

            std::optional<i64> version;
            if (!versionNode || !versionNode.IsScalar() || !(version = ParseInteger(versionNode.Scalar())))
                Error(path, LineOf(versionNode ? versionNode : node), id, kContentSchemaVersionKey,
                      std::format("is missing or not an integer; this build reads {} version {}", schema.Type.ToView(), schema.Version));
            else if (*version != static_cast<i64>(schema.Version))
                Error(path, LineOf(versionNode), id, kContentSchemaVersionKey,
                      std::format("is {}; this build reads {} version {} and has no migration from it", *version, schema.Type.ToView(), schema.Version));

            Parsed parsed;
            parsed.SchemaIndex = schemaIndex;
            parsed.Line = LineOf(node);
            parsed.Definition.Type = schema.Type;
            parsed.Definition.Id = FString(id);
            parsed.Definition.SchemaVersion = schema.Version;
            parsed.Definition.SourcePath = FString(path);
            parsed.Definition.Values.SetNum(schema.Fields.Num());
            parsed.FieldLines.Init(parsed.Line, schema.Fields.Num());
            parsed.FieldOk.Init(true, schema.Fields.Num());
            TArray<bool> written;
            written.Init(false, schema.Fields.Num());

            CheckKeys(path, node, id, "is not a field of this definition type", [&](std::string_view key, const YAML::Node& value)
                      {
                          if (key == kContentTypeKey || key == kContentIdKey || key == kContentSchemaVersionKey)
                              return true;
                          const i32 fieldIndex = schema.FindFieldIndex(key);
                          if (fieldIndex < 0)
                              return false;
                          written[fieldIndex] = true;
                          parsed.FieldLines[fieldIndex] = LineOf(value);
                          parsed.FieldOk[fieldIndex] = ParseField(path, id, schema.Fields[fieldIndex], value, parsed.Definition.Values[fieldIndex]);
                          return true; });

            for (i32 i = 0; i < schema.Fields.Num(); ++i)
            {
                if (written[i])
                    continue;
                const ContentFieldSchema& field = schema.Fields[i];
                if (field.Required)
                {
                    Error(path, parsed.Line, id, field.Name.ToView(), std::format("is missing; it is a required {}", ContentFieldKindName(field.Kind)));
                    parsed.FieldOk[i] = false;
                }
                else
                    parsed.Definition.Values[i] = field.Default;
            }

            // Kept even when a field was refused, so a duplicate ID or a reference to
            // this definition is still reported against it instead of as dangling.
            if (idOk)
                Definitions.Add(std::move(parsed));
        }

        // False when the value was refused (and reported).
        bool ParseField(std::string_view path, std::string_view id, const ContentFieldSchema& field, const YAML::Node& node, ContentValue& out)
        {
            const std::string_view name = field.Name.ToView();
            const i32 line = LineOf(node);
            out.Kind = field.Kind;

            auto expect = [&](std::string_view what)
            {
                Error(path, line, id, name, std::format("is {}; expected {}", DescribeScalar(node), what));
                return false;
            };

            switch (field.Kind)
            {
                case ContentFieldKind::String:
                case ContentFieldKind::Enum:
                case ContentFieldKind::Reference:
                    if (!node.IsScalar())
                        return expect(field.Kind == ContentFieldKind::Reference ? "a content ID" : "text");
                    out.Text = FString(node.Scalar());
                    break;
                case ContentFieldKind::Integer:
                {
                    const auto value = node.IsScalar() ? ParseInteger(node.Scalar()) : std::nullopt;
                    if (!value)
                        return expect("a whole number");
                    out.Integer = *value;
                    break;
                }
                case ContentFieldKind::Number:
                {
                    const auto value = node.IsScalar() ? ParseNumber(node.Scalar()) : std::nullopt;
                    if (!value)
                        return expect("a finite number");
                    out.Components[0] = *value;
                    break;
                }
                case ContentFieldKind::Bool:
                    if (!node.IsScalar() || (node.Scalar() != "true" && node.Scalar() != "false"))
                        return expect("true or false");
                    out.Bool = node.Scalar() == "true";
                    break;
                case ContentFieldKind::Vec3:
                case ContentFieldKind::Vec4:
                {
                    const sizet count = field.Kind == ContentFieldKind::Vec3 ? 3 : 4;
                    if (!node.IsSequence() || node.size() != count)
                        return expect(std::format("a list of {} numbers", count));
                    for (sizet i = 0; i < count; ++i)
                    {
                        const YAML::Node component = node[i];
                        const auto value = component.IsScalar() ? ParseNumber(component.Scalar()) : std::nullopt;
                        if (!value)
                        {
                            Error(path, LineOf(component), id, std::format("{}[{}]", name, i),
                                  std::format("is {}; expected a finite number", DescribeScalar(component)));
                            return false;
                        }
                        out.Components[i] = *value;
                    }
                    break;
                }
                case ContentFieldKind::ReferenceList:
                {
                    if (!node.IsSequence())
                        return expect("a list of content IDs");
                    for (const YAML::Node& item : node)
                    {
                        if (!item.IsScalar())
                        {
                            Error(path, LineOf(item), id, name, std::format("lists {}; expected a content ID", DescribeScalar(item)));
                            return false;
                        }
                        out.References.Add(FString(item.Scalar()));
                    }
                    // A set: the order it is written in carries no meaning.
                    SortStrings(out.References);
                    break;
                }
            }

            i32 component = -1;
            if (const auto problem = CheckValue(field, out, &component))
            {
                const std::string fieldPath = component >= 0 ? std::format("{}[{}]", name, component) : std::string(name);
                Error(path, line, id, fieldPath, *problem);
                return false;
            }
            return true;
        }

        // ── Across files ────────────────────────────────────────────────────
        void IndexAndCheckDuplicates()
        {
            // Sorted by ID, then by where it was written, so a duplicate is always
            // reported against the same first definition whatever the file order.
            std::ranges::sort(AsSpan(Definitions), [](const Parsed& a, const Parsed& b)
                              { return std::forward_as_tuple(a.Definition.Id.ToView(), a.Definition.SourcePath.ToView(), a.Line) <
                                       std::forward_as_tuple(b.Definition.Id.ToView(), b.Definition.SourcePath.ToView(), b.Line); });
            for (i32 i = 1; i < Definitions.Num(); ++i)
            {
                const Parsed& first = Definitions[i - 1];
                const Parsed& again = Definitions[i];
                if (again.Definition.Id == first.Definition.Id)
                    Error(again.Definition.SourcePath.ToView(), again.Line, again.Definition.Id.ToView(), kContentIdKey,
                          std::format("is already defined at {}:{}; IDs are unique across all content", first.Definition.SourcePath.ToView(), first.Line));
            }
            auto& refs = Database->m_IndexByRef;
            refs.reserve(Definitions.Num());
            for (i32 i = 0; i < Definitions.Num(); ++i)
            {
                const Parsed& parsed = Definitions[i];
                const auto id = parsed.Definition.Id.ToView();
                const auto [it, inserted] = refs.emplace(ContentRef::FromId(id).Value, i);
                if (!inserted)
                {
                    const Parsed& first = Definitions[it->second];
                    if (first.Definition.Id != parsed.Definition.Id)
                        Error(parsed.Definition.SourcePath.ToView(), parsed.Line, id, kContentIdKey,
                              std::format("has the same ContentRef as '{}' at {}:{}", first.Definition.Id.ToView(),
                                          first.Definition.SourcePath.ToView(), first.Line));
                }
            }
        }

        [[nodiscard]] i32 FindParsed(std::string_view id) const
        {
            const auto it = std::ranges::lower_bound(AsSpan(Definitions), id, {}, [](const Parsed& p)
                                                     { return p.Definition.Id.ToView(); });
            return it != AsSpan(Definitions).end() && it->Definition.Id.ToView() == id ? static_cast<i32>(it - AsSpan(Definitions).begin()) : -1;
        }

        void ResolveReferences(TArray<TArray<Edge>>& acyclicEdges)
        {
            acyclicEdges.SetNum(Definitions.Num());
            for (i32 d = 0; d < Definitions.Num(); ++d)
            {
                const Parsed& parsed = Definitions[d];
                const ContentTypeSchema& schema = Database->m_Schemas[parsed.SchemaIndex];
                for (i32 f = 0; f < schema.Fields.Num(); ++f)
                {
                    // A value already refused was reported once; resolving its
                    // half-read IDs would only add misleading errors.
                    if (!parsed.FieldOk[f])
                        continue;
                    const ContentFieldSchema& field = schema.Fields[f];
                    const ContentValue& value = parsed.Definition.Values[f];
                    auto check = [&](std::string_view target)
                    {
                        const i32 index = FindParsed(target);
                        if (index < 0)
                        {
                            Error(parsed.Definition.SourcePath.ToView(), parsed.FieldLines[f], parsed.Definition.Id.ToView(), field.Name.ToView(),
                                  std::format("references '{}', which no content file defines", target));
                            return;
                        }
                        const FString& targetType = Definitions[index].Definition.Type;
                        if (targetType != field.ReferenceType)
                        {
                            Error(parsed.Definition.SourcePath.ToView(), parsed.FieldLines[f], parsed.Definition.Id.ToView(), field.Name.ToView(),
                                  std::format("references '{}', which is a {}, not a {}", target, targetType.ToView(), field.ReferenceType.ToView()));
                            return;
                        }
                        if (field.MustBeAcyclic)
                            acyclicEdges[d].Add({ index, f });
                    };
                    if (value.Kind == ContentFieldKind::Reference && field.Kind == ContentFieldKind::Reference)
                        check(value.Text.ToView());
                    else if (value.Kind == ContentFieldKind::ReferenceList && field.Kind == ContentFieldKind::ReferenceList)
                        for (const FString& target : value.References)
                            check(target.ToView());
                }
            }
        }

        // Depth-first over the acyclic edges, in ID order, so the same content
        // always reports the same cycle the same way. Each cycle is reported on
        // the definition where the walk entered it, naming the whole loop.
        void CheckCycles(const TArray<TArray<Edge>>& edges)
        {
            enum class Mark : u8
            {
                Unvisited,
                OnPath,
                Done
            };
            struct Frame
            {
                i32 Node = -1;
                i32 NextEdge = 0;
            };
            TArray<Mark> marks;
            marks.Init(Mark::Unvisited, Definitions.Num());
            TArray<Frame> path;

            for (i32 start = 0; start < Definitions.Num(); ++start)
            {
                if (marks[start] != Mark::Unvisited)
                    continue;
                path.Add({ start, 0 });
                marks[start] = Mark::OnPath;
                while (!path.IsEmpty())
                {
                    Frame& frame = path.Last();
                    if (frame.NextEdge >= edges[frame.Node].Num())
                    {
                        marks[frame.Node] = Mark::Done;
                        path.Pop();
                        continue;
                    }
                    const Edge edge = edges[frame.Node][frame.NextEdge++];
                    if (marks[edge.Target] == Mark::Unvisited)
                    {
                        marks[edge.Target] = Mark::OnPath;
                        path.Add({ edge.Target, 0 });
                    }
                    else if (marks[edge.Target] == Mark::OnPath)
                    {
                        ReportCycle(path, edges, edge.Target);
                    }
                }
            }
        }

        template<typename Frames>
        void ReportCycle(const Frames& path, const TArray<TArray<Edge>>& edges, i32 target)
        {
            i32 begin = 0;
            while (path[begin].Node != target)
                ++begin;
            std::string loop;
            for (i32 i = begin; i < path.Num(); ++i)
                loop += std::format("{} -> ", Definitions[path[i].Node].Definition.Id.ToView());
            loop += Definitions[target].Definition.Id.ToView();

            const Parsed& entered = Definitions[target];
            const Edge& out = edges[target][path[begin].NextEdge - 1];
            const ContentFieldSchema& field = Database->m_Schemas[entered.SchemaIndex].Fields[out.FieldIndex];
            Error(entered.Definition.SourcePath.ToView(), entered.FieldLines[out.FieldIndex], entered.Definition.Id.ToView(), field.Name.ToView(),
                  std::format("is part of a dependency cycle: {}", loop));
        }

        void Commit()
        {
            ContentDatabase& db = *Database;
            db.m_Definitions.Reserve(Definitions.Num());
            for (Parsed& parsed : Definitions)
            {
                const ContentTypeSchema& schema = db.m_Schemas[parsed.SchemaIndex];
                parsed.Definition.Schema = &schema;
                for (i32 i = 0, fieldCount = schema.Fields.Num(); i < fieldCount; ++i)
                {
                    if (const i64 scale = schema.Fields[i].IntegerScale; scale != 1)
                        parsed.Definition.Values[i].Integer *= scale;
                }
                db.m_IndexById.emplace(parsed.Definition.Id.ToStdString(), db.m_Definitions.Num());
                db.m_Definitions.Add(std::move(parsed.Definition));
            }
        }

        ContentDatabase::BuildResult Run(std::span<const ContentTypeSchema> schemas, std::span<const ContentSource> sources)
        {
            AddSchemas(schemas);
            if (Errors.IsEmpty())
            {
                for (const ContentSource& source : sources)
                    ParseSource(source);
                IndexAndCheckDuplicates();
                TArray<TArray<Edge>> acyclicEdges;
                ResolveReferences(acyclicEdges);
                CheckCycles(acyclicEdges);
            }

            ContentDatabase::BuildResult result;
            if (!Errors.IsEmpty())
            {
                std::ranges::sort(AsSpan(Errors), [](const ContentError& a, const ContentError& b)
                                  { return std::forward_as_tuple(a.File.ToView(), a.Line, a.DefinitionId.ToView(), a.Field.ToView(), a.Message.ToView()) <
                                           std::forward_as_tuple(b.File.ToView(), b.Line, b.DefinitionId.ToView(), b.Field.ToView(), b.Message.ToView()); });
                result.Errors = std::move(Errors);
                return result;
            }

            Commit();
            Database->m_Fingerprint.Scheme = FString(Scheme);
            Database->m_Fingerprint.Version = kContentFingerprintVersion;
            Database->m_Fingerprint.DefinitionCount = static_cast<u32>(Database->m_Definitions.Num());
            CanonicalHasher hasher(0);
            WriteCanonical(*Database, &hasher, nullptr);
            Database->m_Fingerprint.Value = hasher.Finish();
            result.Database = Database;
            return result;
        }

        // The canonical serialization (docs/guides/content-definitions.md#the-fingerprint).
        // Writes to the hasher, to readable text, or both, from one sequence.
        static void WriteCanonical(const ContentDatabase& db, CanonicalHasher* hasher, std::string* text)
        {
            auto str = [&](std::string_view label, std::string_view value)
            {
                if (hasher)
                    hasher->WriteString(value);
                if (text)
                    *text += std::format("{} \"{}\"\n", label, value);
            };
            auto u32v = [&](std::string_view label, u32 value)
            {
                if (hasher)
                    hasher->WriteU32(value);
                if (text)
                    *text += std::format("{} {}\n", label, value);
            };
            auto u64v = [&](std::string_view label, u64 value)
            {
                if (hasher)
                    hasher->WriteU64(value);
                if (text)
                    *text += std::format("{} {}\n", label, value);
            };

            str("magic", "olo-content");
            u32v("format", kContentFingerprintVersion);
            str("scheme", db.m_Fingerprint.Scheme.ToView());

            for (const ContentTypeSchema& schema : db.m_Schemas) // sorted by type name
            {
                if (hasher)
                    hasher->BeginSection(schema.Type.ToView());
                if (text)
                    *text += std::format("section \"{}\"\n", schema.Type.ToView());
                u32v("  schema-version", schema.Version);

                // Gameplay fields by name: their declaration order in code does not
                // reach the fingerprint, their names and kinds do.
                TArray<i32> fields;
                for (i32 i = 0; i < schema.Fields.Num(); ++i)
                {
                    if (schema.Fields[i].AffectsGameplay)
                        fields.Add(i);
                }
                std::ranges::sort(AsSpan(fields), {}, [&](i32 i)
                                  { return schema.Fields[i].Name.ToView(); });
                u32v("  fields", static_cast<u32>(fields.Num()));
                for (const i32 i : fields)
                {
                    str("  field", schema.Fields[i].Name.ToView());
                    if (hasher)
                        hasher->WriteU8(static_cast<u8>(schema.Fields[i].Kind));
                    if (text)
                        *text += std::format("  kind {}\n", ContentFieldKindName(schema.Fields[i].Kind));
                }

                u64 count = 0;
                for (const ContentDefinition& definition : db.m_Definitions)
                    count += definition.Type == schema.Type ? 1 : 0;
                u64v("  definitions", count);

                for (const ContentDefinition& definition : db.m_Definitions) // sorted by ID
                {
                    if (definition.Type != schema.Type)
                        continue;
                    str("  id", definition.Id.ToView());
                    for (const i32 i : fields)
                        WriteValue(definition.Values[i], schema.Fields[i].Name.ToView(), hasher, text);
                }
            }
        }

        static void WriteValue(const ContentValue& value, std::string_view name, CanonicalHasher* hasher, std::string* text)
        {
            switch (value.Kind)
            {
                case ContentFieldKind::String:
                case ContentFieldKind::Enum:
                case ContentFieldKind::Reference:
                    if (hasher)
                        hasher->WriteString(value.Text.ToView());
                    if (text)
                        *text += std::format("    {} \"{}\"\n", name, value.Text.ToView());
                    break;
                case ContentFieldKind::Integer:
                    if (hasher)
                        hasher->WriteI64(value.Integer);
                    if (text)
                        *text += std::format("    {} {}\n", name, value.Integer);
                    break;
                case ContentFieldKind::Bool:
                    if (hasher)
                        hasher->WriteBool(value.Bool);
                    if (text)
                        *text += std::format("    {} {}\n", name, value.Bool ? "true" : "false");
                    break;
                case ContentFieldKind::Number:
                case ContentFieldKind::Vec3:
                case ContentFieldKind::Vec4:
                {
                    const i32 count = value.Kind == ContentFieldKind::Number ? 1 : (value.Kind == ContentFieldKind::Vec3 ? 3 : 4);
                    if (text)
                        *text += std::format("    {}", name);
                    for (i32 i = 0; i < count; ++i)
                    {
                        if (hasher)
                            hasher->WriteF64(value.Components[i]);
                        if (text)
                            *text += std::format(" {:#018x}", CanonicalHasher::CanonicalBits(value.Components[i]));
                    }
                    if (text)
                        *text += '\n';
                    break;
                }
                case ContentFieldKind::ReferenceList:
                    if (hasher)
                    {
                        hasher->WriteU64(static_cast<u64>(value.References.Num()));
                        for (const FString& id : value.References)
                            hasher->WriteString(id.ToView());
                    }
                    if (text)
                    {
                        *text += std::format("    {} [", name);
                        for (i32 i = 0; i < value.References.Num(); ++i)
                            *text += std::format("{}\"{}\"", i > 0 ? ", " : "", value.References[i].ToView());
                        *text += "]\n";
                    }
                    break;
            }
        }
    };

    // ── ContentDatabase ─────────────────────────────────────────────────────

    ContentDatabase::BuildResult ContentDatabase::Build(std::string_view scheme, std::span<const ContentTypeSchema> schemas,
                                                        std::span<const ContentSource> sources)
    {
        OLO_PROFILE_FUNCTION();
        ContentDatabaseBuilder builder;
        builder.Scheme = scheme;
        return builder.Run(schemas, sources);
    }

    const ContentDefinition* ContentDatabase::Find(std::string_view id) const
    {
        const auto it = m_IndexById.find(std::string(id));
        return it != m_IndexById.end() ? &m_Definitions[it->second] : nullptr;
    }

    const ContentDefinition* ContentDatabase::Find(ContentRef ref) const
    {
        const auto it = m_IndexByRef.find(ref.Value);
        return it != m_IndexByRef.end() ? &m_Definitions[it->second] : nullptr;
    }

    TArray<const ContentDefinition*> ContentDatabase::GetDefinitions(std::string_view type) const
    {
        TArray<const ContentDefinition*> result;
        for (const ContentDefinition& definition : m_Definitions)
        {
            if (definition.Type.ToView() == type)
                result.Add(&definition);
        }
        return result;
    }

    std::string ContentDatabase::DescribeCanonicalForm() const
    {
        std::string text;
        ContentDatabaseBuilder::WriteCanonical(*this, nullptr, &text);
        return text;
    }
} // namespace OloEngine
