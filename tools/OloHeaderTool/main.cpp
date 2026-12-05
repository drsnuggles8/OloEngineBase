// OloHeaderTool — Generates scripting bindings from OLO_PROPERTY() annotations,
// plus the ECS AllComponents type list from `struct *Component` definitions.
//
// Scans C++ headers and emits:
//   1. C++ Mono getter/setter functions       (ScriptGlueBindings.inl)
//   2. C++ OLO_ADD_INTERNAL_CALL registrations (ScriptGlueRegistrations.inl)
//   3. C# proxy Component classes             (Components.Generated.cs)
//   4. C# InternalCall declarations           (InternalCalls.Generated.cs)
//   5. The AllComponents type list            (AllComponents.Generated.inl)
//      — one entry per `struct *Component` definition under the scan dir,
//        included by Scene/Components.h. This collapses one of the six
//        hand-maintained ECS component touch-points into codegen so a new
//        component is registered for scene-copy / prefab / HasComponent<T>()
//        automatically instead of by remembering to edit the tuple.
//   6. The save-game capture/restore lists     (SaveGameComponentCapture/
//      Restore.Generated.inl) — the SAVE_COMPONENT(...) and
//      TRY_LOAD_COMPONENT(...) enumerations #include'd by
//      SaveGame/SaveGameSerializer.cpp. Same `struct *Component` scan as the
//      tuple, minus a save-game-specific exclusion set (components without a
//      SaveGameComponentSerializer::Serialize() overload). Collapses the two
//      most dangerous unguarded ECS touch-points — a component missing from
//      either list was silently dropped from every save-game.
//   7. The Scene OnComponent{Added,Removed} no-op lists (OnComponentAdded/
//      Removed.Generated.inl in the same Scene/Generated dir) — the
//      OLO_ON_COMPONENT_ADDED_NOOP(T) / OLO_ON_COMPONENT_REMOVED_NOOP(T)
//      invocations #include'd by Scene/Scene.cpp. Same `struct *Component` scan
//      as the tuple, minus two custom-handler exclusion sets (the components
//      whose add/remove callback is hand-written because it does real init/
//      teardown). The OnComponentAdded/Removed primary templates are
//      declaration-only, so a component added/removed without a specialization
//      is an engine/editor link error — this collapses the touch-point while
//      keeping that link error as the safety net for anything mis-excluded.
//   8. The Scene serializer per-component serialize/deserialize blocks
//      (Scene{Serialize,Deserialize}Components.Generated.inl in the same
//      Scene/Generated dir) — one `if (entity.HasComponent<T>()) { … }` /
//      `if (auto node = entity["T"]; node) { … }` block per component whose
//      EVERY data member is a primitive / glm::vec* / std::string (a separate
//      full data-member scan, NOT the OLO_PROPERTY scan — the serializer
//      persists every field, not just script-exposed ones), minus the
//      kComponentsCustomSerialize exclusion set. #include'd by
//      SceneSerializer.cpp. Enum, AssetHandle, and Ref<T> (of an Asset-derived T)
//      fields, std::vector of a trivial element, all-trivial nested structs,
//      std::unordered_set of a sortable trivial scalar, and std::unordered_map
//      keyed by std::string are handled too; a component with any STILL-unhandled
//      non-trivial field (std::array, a non-string-keyed map, Ref<T> of a
//      non-asset type, …) is classified non-trivial and stays hand-written.
//      Collapses the last big *unguarded* ECS touch-point — a forgotten field was
//      silent scene-data loss.
//   9. The MCP `olo_entity_set_field` writable-field registry
//      (McpFieldRegistry.Generated.inl, #include'd by
//      OloEditor/src/MCP/McpGenericFieldWrite.h). One entry per public,
//      JSON-coercible member of every component (reusing the item 8 field scan),
//      PLUS a small allowlisted set of setter-based entries reusing the
//      OLO_PROPERTY scan (item 1's data source) for a component whose fields live
//      behind a private member reached only through a Get/Set expression pair —
//      see EmitMcpSetterFields' comment (issue #607's AudioSourceComponent slice).
//
// Usage (engine mode):
//   OloHeaderTool <scan_dir> <cpp_out_dir> <cs_out_dir> <scene_out_dir> <savegame_out_dir>
//                 <mcp_out_dir> <visualscript_out_dir> [--depfile <path> --stamp <path>]
//
// Usage (module mode, issue #1731): one native game module, scanned from a root of
// its own and written to an output root of its own, so that no game type enters
// any file listed above. See the "Module mode" banner further down.
//   OloHeaderTool --module <name> --namespace <namespace> --engine-scan <dir>
//                 --module-scan <dir> --cpp-out <dir> --cs-out <dir>
//                 [--depfile <path> --stamp <path>]
//
// The two options build-graph-integrate the tool (issue #758): --depfile records
// the directory tree the scan actually depends on so `add_custom_command(DEPFILE)`
// can skip the scan when nothing changed, and --stamp gives that rule an output it
// can settle on. Both are opt-in; without them the tool behaves exactly as before
// and stays usable standalone.

#include "ComponentClassifier.h"
#include "TextParsing.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <filesystem>
// Process id, for the per-process temp-file suffix in WriteIfChanged. The tool
// links no engine code, so this is the only identity mechanism available to it.
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif
#include <format>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;
using OloHeaderTool::ComponentSerInfo;
using OloHeaderTool::PropType;
using OloHeaderTool::SerField;
using OloHeaderTool::Detail::PeelSerializeMarker;
using OloHeaderTool::Detail::ReplaceAll;
using OloHeaderTool::Detail::StripPrefix;
using OloHeaderTool::Detail::Trim;

// ─── Data Structures ────────────────────────────────────────────────────────────

struct PropertyDef
{
    std::string scriptName; // Name exposed to scripts (e.g., "Color")
    PropType type{ PropType::Unknown };
    std::string cppField;  // C++ field name (e.g., "m_Color")
    std::string customGet; // Custom getter expression (empty = direct field)
    std::string customSet; // Custom setter expression (empty = direct field)
    // The type came from a `Type = "..."` override rather than from the member's
    // own C++ type, so `type` says how the value crosses to C#, not what the member
    // is. Module mode's inspector field table addresses the member itself and so
    // must not trust `type` for such a property.
    bool typeOverridden = false;
    bool mcpOnly = false;
    std::string mcpMin;
    std::string mcpMax;
};

struct ComponentDef
{
    std::string name;       // e.g., "DirectionalLightComponent"
    std::string sourceFile; // e.g., "Components.h"
    std::vector<PropertyDef> properties;
};

// ─── Type Mapping ───────────────────────────────────────────────────────────────

static PropType CppTypeToPropType(const std::string& t)
{
    if (t == "f32" || t == "float")
        return PropType::Float;
    if (t == "bool")
        return PropType::Bool;
    if (t == "i32" || t == "int")
        return PropType::Int;
    if (t == "u32")
        return PropType::UInt;
    // AssetHandle is a UUID typedef (u64 wrapper) with implicit operator u64() /
    // implicit ctor(u64), so getter/setter codegen can treat it as a plain 64-bit
    // scalar. UUID itself isn't mapped here — entity IDs cross the Mono boundary
    // separately and exposing them as authored properties would be a footgun.
    // The qualified spelling is how a native game module writes it (issue #1731): its
    // components are not declared inside namespace OloEngine.
    if (t == "u64" || t == "AssetHandle" || t == "OloEngine::AssetHandle")
        return PropType::U64;
    if (t == "glm::vec2")
        return PropType::Vec2;
    if (t == "glm::vec3")
        return PropType::Vec3;
    if (t == "glm::vec4")
        return PropType::Vec4;
    if (t == "std::string")
        return PropType::String;
    return PropType::Unknown;
}

static PropType StringToPropType(const std::string& s)
{
    if (s == "float")
        return PropType::Float;
    if (s == "bool")
        return PropType::Bool;
    if (s == "int")
        return PropType::Int;
    if (s == "uint")
        return PropType::UInt;
    if (s == "ulong" || s == "u64" || s == "AssetHandle")
        return PropType::U64;
    if (s == "vec2")
        return PropType::Vec2;
    if (s == "vec3")
        return PropType::Vec3;
    if (s == "vec4")
        return PropType::Vec4;
    if (s == "string")
        return PropType::String;
    return PropType::Unknown;
}

static bool IsScalar(PropType t)
{
    return t == PropType::Float || t == PropType::Bool || t == PropType::Int || t == PropType::UInt || t == PropType::U64;
}

static std::string CppReturnType(PropType t)
{
    switch (t)
    {
        case PropType::Float:
            return "float";
        case PropType::Bool:
            return "bool";
        case PropType::Int:
            return "int";
        case PropType::UInt:
            return "unsigned int";
        case PropType::U64:
            return "u64";
        default:
            return "void";
    }
}

static std::string GlmType(PropType t)
{
    switch (t)
    {
        case PropType::Vec2:
            return "glm::vec2";
        case PropType::Vec3:
            return "glm::vec3";
        case PropType::Vec4:
            return "glm::vec4";
        default:
            return "";
    }
}

static std::string CsType(PropType t)
{
    switch (t)
    {
        case PropType::Float:
            return "float";
        case PropType::Bool:
            return "bool";
        case PropType::Int:
            return "int";
        case PropType::UInt:
            return "uint";
        case PropType::U64:
            return "ulong";
        case PropType::Vec2:
            return "Vector2";
        case PropType::Vec3:
            return "Vector3";
        case PropType::Vec4:
            return "Vector4";
        case PropType::String:
            return "string";
        default:
            return "???";
    }
}

// ─── String Utilities ──────────────────────────────────────────────────────────

// Strips /* ... */ block comment content from a single line, updating the
// inBlockComment state for multi-line comments.  Returns the line with
// block-comment regions removed.
static std::string StripBlockComments(const std::string& input, bool& inBlockComment)
{
    std::string stripped;
    stripped.reserve(input.size());
    size_t pos = 0;
    while (pos < input.size())
    {
        if (inBlockComment)
        {
            if (auto end = input.find("*/", pos); end != std::string::npos)
            {
                inBlockComment = false;
                pos = end + 2;
            }
            else
            {
                pos = input.size();
            }
        }
        else
        {
            auto blockStart = input.find("/*", pos);
            if (blockStart != std::string::npos)
            {
                stripped += input.substr(pos, blockStart - pos);
                inBlockComment = true;
                pos = blockStart + 2;
            }
            else
            {
                stripped += input.substr(pos);
                pos = input.size();
            }
        }
    }
    return stripped;
}

// Splits a multi-statement expression (separated by ';') and emits each
// statement on its own line.  'if' statements without braces are split so
// that the condition and body appear on separate lines (Allman-compatible).
static void EmitStatements(std::ostream& out, const std::string& indent, const std::string& expr)
{
    // Split by ';'
    std::vector<std::string> parts;
    std::istringstream iss(expr);
    std::string part;
    while (std::getline(iss, part, ';'))
    {
        auto trimmed = Trim(part);
        if (!trimmed.empty())
            parts.push_back(trimmed);
    }

    for (auto const& stmt : parts)
    {
        // Detect "if (...) body" pattern — split condition and body onto separate lines.
        if (stmt.starts_with("if ") || stmt.starts_with("if("))
        {
            if (auto openParen = stmt.find('('); openParen != std::string::npos)
            {
                int depth = 0;
                size_t closeParen = std::string::npos;
                for (size_t i = openParen; i < stmt.size(); ++i)
                {
                    if (stmt[i] == '(')
                        ++depth;
                    else if (stmt[i] == ')')
                    {
                        --depth;
                        if (depth == 0)
                        {
                            closeParen = i;
                            break;
                        }
                    }
                    else
                    {
                        // No additional handling required.
                    }
                }

                if (closeParen != std::string::npos && closeParen + 1 < stmt.size())
                {
                    auto condition = stmt.substr(0, closeParen + 1);
                    auto body = Trim(stmt.substr(closeParen + 1));
                    out << indent << condition << "\n";
                    out << indent << "    " << body << ";\n";
                    continue;
                }
            }
        }

        out << indent << stmt << ";\n";
    }
}

// ─── Metadata Parser ───────────────────────────────────────────────────────────

// Parses key="value" pairs from OLO_PROPERTY(...) content.
// Handles nested quotes and skips whitespace.
static std::map<std::string, std::string> ParseMetadata(const std::string& content)
{
    std::map<std::string, std::string> result;
    size_t i = 0;
    while (i < content.size())
    {
        // Skip whitespace and commas
        while (i < content.size() && (content[i] == ' ' || content[i] == '\t' || content[i] == ','))
            ++i;
        if (i >= content.size())
            break;

        // Read key
        auto keyStart = i;
        while (i < content.size() && content[i] != '=' && content[i] != ' ' && content[i] != ',')
            ++i;
        std::string key = Trim(content.substr(keyStart, i - keyStart));

        // Skip whitespace and '='
        while (i < content.size() && (content[i] == ' ' || content[i] == '='))
            ++i;
        if (i >= content.size())
            break;

        // Read value — either quoted string or unquoted token
        std::string value;
        if (content[i] == '"')
        {
            ++i; // skip opening quote
            auto valStart = i;
            while (i < content.size() && content[i] != '"')
                ++i;
            value = content.substr(valStart, i - valStart);
            if (i < content.size())
                ++i; // skip closing quote
        }
        else
        {
            auto valStart = i;
            while (i < content.size() && content[i] != ',' && content[i] != ' ')
                ++i;
            value = Trim(content.substr(valStart, i - valStart));
        }

        if (!key.empty())
            result[key] = value;
    }
    return result;
}

// ─── OLO_SERIALIZE(...) marker helpers ───────────────────────────────────────

// ─── Scan Input Tracking (depfile emission, issue #758) ────────────────────────
//
// Every collector below walks `scanDir` recursively, so the tool's real input is a
// *directory tree*, not a file list a build system could hard-code. The tool
// therefore records what it actually looked at and writes a Make-format depfile for
// `add_custom_command(... DEPFILE ...)`, so the build graph re-runs codegen exactly
// when one of those headers changes instead of on every build.
//
// What the depfile records is precisely the set of headers READ, which covers
// EDITING one. It cannot cover a header being ADDED or DELETED — a depfile can only
// name paths that existed during the last run — so that case is handled separately
// by a CONFIGURE_DEPENDS glob in tools/OloHeaderTool/CMakeLists.txt. Splitting the
// job this way is deliberate, and follows from a measurement:
//
//   The obvious depfile trick for "the file set changed" is to also list every
//   visited DIRECTORY, since a directory's mtime moves when an entry is created or
//   removed inside it. That works perfectly under Ninja. Under the Visual Studio
//   generator it breaks the rule completely: CMake funnels the depfile into
//   MSBuild's AdditionalInputs, whose up-to-date check cannot satisfy a directory
//   entry, so the CustomBuild is considered out of date on EVERY build and the scan
//   never stops running — the exact cost this whole change exists to remove.
//   Measured on VS 18 2026: 4.3 s per no-op build with directories listed, 1.0 s
//   without. So the depfile carries files only, on every generator.
//
// The walk is cached and shared: the five collectors used to walk the tree five
// times over. Order is deliberately left exactly as `recursive_directory_iterator`
// produced it — CollectStructBodies and CollectAssetTypes are both
// first-definition-wins, so sorting the header list could silently change which
// definition of an ambiguous leaf name lands in the generated output.
namespace
{
    std::set<fs::path> g_ScannedFiles;

    // Absolute, forward-slash spelling of `p` for the depfile. Forward slashes
    // are deliberate: CMake reads any slash or backslash as a directory
    // separator, but a backslash is ALSO the depfile grammar's escape character,
    // so a Windows-native path is ambiguous where a generic one is not.
    std::string DepPath(const fs::path& p)
    {
        std::error_code ec;
        fs::path abs = fs::absolute(p, ec);
        if (ec)
            abs = p;
        return abs.lexically_normal().generic_string();
    }

    // Set when the tree walk could not complete. A partial walk must never reach
    // the emitters: it would look exactly like "these components no longer exist"
    // and quietly write truncated component lists. main() checks this and fails.
    bool g_ScanFailed = false;

    // Recursively enumerate every header the collectors read, recording each one
    // for the depfile. Cached per scan root — every collector shares one walk of
    // it. Engine mode has one root; module mode (issue #1731) has two, the engine
    // tree it reads for type context and the module tree it generates for, and both
    // land in g_ScannedFiles because an edit under either can change the output.
    //
    // Iterated through std::error_code rather than the throwing overload: a single
    // unreadable directory (permissions, a broken junction, a file vanishing
    // mid-walk) would otherwise escape as fs::filesystem_error and, with no handler
    // anywhere in this tool, terminate the process with no usable diagnostic.
    const std::vector<fs::path>& ScannedHeaders(const fs::path& scanDir)
    {
        static std::map<fs::path, std::vector<fs::path>> walks;
        const auto [walkIt, firstWalk] = walks.try_emplace(scanDir);
        std::vector<fs::path>& headers = walkIt->second;
        if (!firstWalk)
            return headers;

        std::error_code ec;
        fs::recursive_directory_iterator it(scanDir, ec);
        if (ec)
        {
            std::cerr << "ERROR: Failed to open scan directory " << scanDir << ": " << ec.message() << "\n";
            g_ScanFailed = true;
            return headers;
        }

        const fs::recursive_directory_iterator end;
        for (; it != end; it.increment(ec))
        {
            if (ec)
            {
                // Stop rather than continue: after a failed increment the iterator
                // has no defined position to advance from, so retrying it risks
                // spinning. The build fails either way — see g_ScanFailed.
                std::cerr << "ERROR: Failed while walking " << scanDir << ": " << ec.message() << "\n";
                g_ScanFailed = true;
                break;
            }

            const bool isFile = it->is_regular_file(ec);
            if (ec)
            {
                std::cerr << "ERROR: Failed to stat " << it->path() << ": " << ec.message() << "\n";
                g_ScanFailed = true;
                break;
            }
            if (!isFile)
                continue;
            if (auto ext = it->path().extension().string(); ext != ".h" && ext != ".hpp")
                continue;
            headers.push_back(it->path());
            g_ScannedFiles.insert(it->path());
        }

        // A failed increment can leave the iterator equal to `end`, in which case
        // the loop exits WITHOUT re-entering the body — so the check above would
        // never see it and a truncated scan would pass for a complete one. Re-check
        // here; that silent-partial-result path is the whole reason this is
        // error_code-driven in the first place.
        if (ec && !g_ScanFailed)
        {
            std::cerr << "ERROR: Failed while walking " << scanDir << ": " << ec.message() << "\n";
            g_ScanFailed = true;
        }
        return headers;
    }
} // namespace

// ─── Header Parser ─────────────────────────────────────────────────────────────

// `unmappedProperties`, when given, receives "Type::member" for every OLO_PROPERTY
// that produces no binding because its member type maps to no script type and it
// carries no Type override. Engine mode passes nothing (such a marker is tolerated
// there); module mode (issue #1731) reports each one, since a property that quietly
// has no C# accessor is found only when a script fails to compile.
static std::vector<ComponentDef> ParseHeaders(const fs::path& scanDir,
                                              std::vector<std::string>* unmappedProperties = nullptr)
{
    std::vector<ComponentDef> components;

    for (auto const& headerPath : ScannedHeaders(scanDir))
    {
        // Skip the header that DEFINES the marker macros. It mentions
        // OLO_PROPERTY in its #define and in its doc comments, none of which sit
        // inside a component struct, so scanning it only ever produces a bogus
        // "OLO_PROPERTY found outside struct" warning.
        if (headerPath.filename() == "ComponentReflection.h")
            continue;

        std::ifstream file(headerPath);
        if (!file.is_open())
            continue;

        // Quick check: does this file contain OLO_PROPERTY?
        std::string fileContent((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());
        if (fileContent.find("OLO_PROPERTY") == std::string::npos)
            continue;

        // Parse line by line
        std::istringstream stream(fileContent);
        std::string line;
        std::string currentComponent;
        int braceDepth = 0;
        bool insideStruct = false;
        std::vector<std::string> pendingMetadataList;

        // Track struct names paired with their opening brace depth for nesting
        std::vector<std::pair<std::string, int>> structStack;

        // Map component name → index in components vector
        std::map<std::string, size_t> compMap;

        bool inBlockComment = false;

        while (std::getline(stream, line))
        {
            std::string trimmed = Trim(line);

            // Strip block comments and track state across lines.
            trimmed = Trim(StripBlockComments(trimmed, inBlockComment));
            if (trimmed.empty() && inBlockComment)
                continue;

            // Track struct/class declarations
            // Match: "struct Name" or "struct Name {"  (skip forward declarations with ;)
            if ((trimmed.starts_with("struct ") || trimmed.starts_with("class ")) &&
                trimmed.find(';') == std::string::npos)
            {
                // Extract name: "struct Foo" or "struct Foo {" or "struct Foo : Base {"
                auto nameStart = trimmed.find(' ') + 1;
                auto nameEnd = trimmed.find_first_of(" :{", nameStart);
                if (nameEnd == std::string::npos)
                    nameEnd = trimmed.size();
                std::string name = Trim(trimmed.substr(nameStart, nameEnd - nameStart));

                if (!name.empty() && name.find('(') == std::string::npos)
                {
                    // Check if this line also opens a brace
                    if (trimmed.find('{') != std::string::npos)
                    {
                        // Don't increment braceDepth here — the generic
                        // brace-tracking loop below will count it.
                        structStack.emplace_back(name, braceDepth);
                        currentComponent = name;
                        insideStruct = true;
                    }
                    else
                    {
                        // Next line might have the brace — mark pending
                        structStack.emplace_back(name, braceDepth);
                        currentComponent = name;
                        insideStruct = false; // Will become true when we see {
                    }
                }
            }

            // Track braces
            for (char c : trimmed)
            {
                if (c == '{')
                {
                    ++braceDepth;
                    if (!currentComponent.empty() && !insideStruct)
                        insideStruct = true;
                }
                else if (c == '}')
                {
                    --braceDepth;
                    // Pop all structs whose opening depth >= current braceDepth
                    while (!structStack.empty() && structStack.back().second >= braceDepth)
                    {
                        structStack.pop_back();
                    }
                    currentComponent = structStack.empty() ? "" : structStack.back().first;
                    insideStruct = !structStack.empty();
                    braceDepth = std::max(braceDepth, 0);
                }
                else
                {
                    // No additional handling required.
                }
            }

            // Check for OLO_PROPERTY(...) — skip if inside a line comment
            if (auto propPos = trimmed.find("OLO_PROPERTY("); propPos != std::string::npos)
            {
                if (auto commentPos = trimmed.find("//"); commentPos != std::string::npos && commentPos < propPos)
                {
                    continue; // OLO_PROPERTY is inside a comment — ignore
                }
                // Extract the content between OLO_PROPERTY( and )
                auto parenStart = propPos + 13; // length of "OLO_PROPERTY("
                // Find matching closing paren (handle nested parens, multi-line)
                std::string content = trimmed.substr(parenStart);
                int depth = 1;
                size_t scanPos = 0;
                bool streamExhausted = false;
                while (depth > 0)
                {
                    while (scanPos < content.size() && depth > 0)
                    {
                        if (content[scanPos] == '(')
                            ++depth;
                        else if (content[scanPos] == ')')
                            --depth;
                        else
                        { /* No additional handling required. */
                        }
                        if (depth > 0)
                            ++scanPos;
                    }
                    if (depth > 0)
                    {
                        // Closing paren on a subsequent line — keep reading
                        std::string nextLine;
                        if (!std::getline(stream, nextLine))
                        {
                            streamExhausted = true;
                            break;
                        }
                        // Strip block comments from continuation line
                        std::string cleaned = Trim(StripBlockComments(Trim(nextLine), inBlockComment));
                        content += ' ';
                        content += cleaned;
                    }
                }
                if (depth > 0)
                {
                    std::cerr << "WARNING: Unterminated OLO_PROPERTY( in "
                              << headerPath.filename().string() << "\n";
                    if (streamExhausted)
                        break; // Exit the outer file-reading loop
                    continue;
                }
                pendingMetadataList.push_back(content.substr(0, scanPos));
                continue; // The NEXT line has the field declaration (or another OLO_PROPERTY)
            }

            // Process pending OLO_PROPERTY(s) — parse the field declaration
            if (!pendingMetadataList.empty())
            {

                if (currentComponent.empty())
                {
                    std::cerr << "WARNING: OLO_PROPERTY found outside struct in "
                              << headerPath.filename().string() << "\n";
                    pendingMetadataList.clear();
                    continue;
                }

                // Skip access specifiers, comments, blank lines — retry on next line.
                if (trimmed.starts_with("//") || trimmed.starts_with("/*") ||
                    trimmed.starts_with("private:") || trimmed.starts_with("public:") ||
                    trimmed.starts_with("protected:") || trimmed.empty())
                {
                    continue; // pendingMetadataList stays populated for next line
                }

                // Peel a leading OLO_SERIALIZE(...) scene-serializer directive off the
                // anchor line. It is not a script binding, so it must not be mistaken for
                // the field anchor (which would drop the pending OLO_PROPERTY and re-bind
                // it to a later field). On its own line the remainder is empty → retry on
                // the next line. Glued to the field (`OLO_SERIALIZE(Skip) f32 m_X = 1;`)
                // the remainder IS the field declaration — parse it as the anchor, so the
                // marker/field on one line works exactly as the scene-serializer scan
                // (ParseComponentFields) already handles it.
                if (std::string sArgs, sRest; PeelSerializeMarker(trimmed, sArgs, sRest))
                {
                    if (sRest.empty())
                        continue; // marker alone on its line — pending stays for next line
                    trimmed = sRest;
                }

                // Parse field type and name from anchor line, e.g.:
                //   "glm::vec3 m_Color = { 1.0f, 1.0f, 1.0f };"
                //   "f32 m_Intensity = 1.0f;"
                //   "SceneCamera Camera;"
                std::string fieldType;
                std::string fieldName;
                {
                    std::istringstream tokens(trimmed);
                    tokens >> fieldType;
                    tokens >> fieldName;
                    auto cutPos = fieldName.find_first_of("={;");
                    if (cutPos != std::string::npos)
                        fieldName.resize(cutPos);
                }

                if (fieldName.empty())
                {
                    pendingMetadataList.clear();
                    continue;
                }

                // Process each stacked OLO_PROPERTY against this field line
                for (auto const& pendingMeta : pendingMetadataList)
                {
                    auto meta = ParseMetadata(pendingMeta);

                    // Honour Skip metadata — useful for fields that should not
                    // be exposed to scripts.
                    if (auto it = meta.find("Skip"); it != meta.end() && it->second != "false")
                        continue;

                    PropertyDef prop;
                    prop.cppField = fieldName;
                    prop.mcpOnly = meta.contains("MCPOnly") && meta.at("MCPOnly") == "true";
                    if (meta.contains("Min"))
                        prop.mcpMin = meta.at("Min");
                    if (meta.contains("Max"))
                        prop.mcpMax = meta.at("Max");

                    // Determine script name: metadata Name, or strip m_ prefix
                    if (auto it = meta.find("Name"); it != meta.end())
                        prop.scriptName = it->second;
                    else
                        prop.scriptName = StripPrefix(fieldName, "m_");

                    // Determine type: metadata Type override, or derive from C++ type
                    if (auto it = meta.find("Type"); it != meta.end())
                    {
                        prop.type = StringToPropType(it->second);
                        prop.typeOverridden = true;
                    }
                    else
                    {
                        prop.type = CppTypeToPropType(fieldType);
                    }

                    if (prop.type == PropType::Unknown)
                    {
                        if (meta.find("Get") == meta.end())
                        {
                            if (unmappedProperties)
                                unmappedProperties->push_back(std::format("{}::{}", currentComponent, fieldName));
                            continue;
                        }
                        std::cerr << "WARNING: OLO_PROPERTY on " << currentComponent
                                  << "::" << fieldName
                                  << " has custom Get but no Type override\n";
                        continue;
                    }

                    // Custom getter/setter — full expressions using 'comp'
                    if (auto it = meta.find("Get"); it != meta.end())
                        prop.customGet = it->second;
                    if (auto it = meta.find("Set"); it != meta.end())
                        prop.customSet = it->second;

                    // Find or create ComponentDef
                    auto [it, inserted] = compMap.try_emplace(currentComponent, components.size());
                    if (inserted)
                    {
                        components.push_back({ currentComponent,
                                               headerPath.filename().string(),
                                               {} });
                    }
                    components[it->second].properties.push_back(prop);
                }
                pendingMetadataList.clear();
            }
        }
    }

    // Sort by component name for deterministic output
    std::ranges::sort(components,
                      [](const ComponentDef& a, const ComponentDef& b)
                      { return a.name < b.name; });

    return components;
}

// ─── Component Struct Collector (for the AllComponents tuple) ─────────────────────

// Components intentionally kept OUT of the AllComponents tuple. This MUST mirror
// the `kNotInTuple` set in OloEngine/tests/ComponentTupleCoverageTest.cpp — that
// test guards the generated tuple in both directions, but it cannot catch a
// runtime-only component that the generator wrongly *adds* to the tuple, so these
// two lists are the shared source of truth and have to be kept in sync. See the
// test for the per-entry rationale:
//   * IDComponent / TagComponent — entity identity, copied by hand in Scene.cpp.
//   * *StateComponent / UIResolvedRectComponent — per-tick runtime-derived state,
//     recomputed each frame and never copied / serialized / script-registered.
static const std::set<std::string> kComponentsNotInTuple = {
    "IDComponent",
    "TagComponent",
    "UIResolvedRectComponent",
    "DialogueStateComponent",
    "SpringBoneStateComponent",
    "NoiseAnimationStateComponent",
    "RetargetingStateComponent",
    "FootIKStateComponent",
    "LocomotionStateComponent",
    "WorldTransformComponent",
    // Runtime projectile flight snapshot; spawned and destroyed during play.
    "ProjectileComponent",
    "ImpactDecalComponent",
};

// Components intentionally kept OUT of the save-game capture/restore lists
// (the SAVE_COMPONENT / TRY_LOAD_COMPONENT enumerations in SaveGameSerializer.cpp).
// This is DELIBERATELY NOT the same set as kComponentsNotInTuple — save-games and
// the scene-copy tuple have different membership:
//   * IDComponent / TagComponent — excluded from the tuple (hand-copied identity)
//     but ARE persisted by save-games, so they are NOT in this set.
//   * The four per-tick runtime *StateComponent / UIResolvedRectComponent are
//     excluded from BOTH (recomputed each frame, never serialized).
//   * AudioSoundGraphComponent / LocalizedTextComponent ARE in the tuple (they
//     round-trip through scene YAML) but have no SaveGameComponentSerializer::
//     Serialize() overload yet, so they cannot appear in the SAVE_COMPONENT list
//     (it would fail to compile) — excluded here until a serializer is added.
// A component is in this set iff it has no save serializer. Mirror this with the
// REGISTER_SAVE_COMPONENT list in SaveGameComponentSerializer.cpp; the guard test
// SaveGameComponentSerializerCoverageTest fails if the generated lists and the
// registered serializers drift apart. To make a listed component saveable, add a
// Serialize() overload + REGISTER_SAVE_COMPONENT and remove it from this set.
static const std::set<std::string> kComponentsNotInSaveGame = {
    "UIResolvedRectComponent",
    "SpringBoneStateComponent",
    "NoiseAnimationStateComponent",
    "RetargetingStateComponent",
    "FootIKStateComponent",
    "LocomotionStateComponent",
    "WorldTransformComponent",
    "AudioSoundGraphComponent",
    "LocalizedTextComponent",
    // Runtime debris marker (issue #459): spawned at play time, never authored,
    // and transient eye-candy — deliberately not persisted through save-games (a
    // saved mid-explosion would restore orphaned chunks). DestructibleComponent,
    // by contrast, HAS a serializer and is NOT in this set.
    "DebrisComponent",
    // Runtime projectile and impact-decal entities are transient.
    "ProjectileComponent",
    "ImpactDecalComponent",
};

// Components whose Scene::OnComponentAdded<T> specialization is HAND-WRITTEN in
// Scene.cpp — either it does real init work, or it is an intentionally-empty
// exception whose inline comment documents why (and must not be regenerated).
// Every OTHER `struct *Component` gets a generated no-op
// `template<> void Scene::OnComponentAdded<T>(Entity, T&) {}`.
//
// DELIBERATELY a THIRD, distinct exclusion set — unrelated to scene-copy tuple
// membership (kComponentsNotInTuple) or save serialization (kComponentsNotInSaveGame).
// It even differs from the remove set below: CameraComponent / CinematicComponent /
// LocalizedTextComponent / AudioSoundGraphComponent do real work on ADD but their
// removal is a plain no-op, while Rigidbody2D / SpringBone / NoiseAnimation are the
// reverse (no-op add, real teardown on remove).
//
// Self-checking against drift: the OnComponentAdded primary template is
// declaration-only, so a component listed here but lacking a hand-written
// specialization is an engine LINK error, and a component with a hand-written
// body NOT listed here is a DUPLICATE-DEFINITION compile error against the
// generated no-op. ComponentHandlerCoverageTest also guards the generated list.
// NOTE: `Skeleton` is intentionally absent — it is not a `struct *Component`, so
// the scan never emits it and its no-op specialization stays hand-written.
static const std::set<std::string> kComponentsCustomOnAdd = {
    "CameraComponent",
    "LocalizedTextComponent",
    "CinematicComponent",
    "AudioSoundGraphComponent",
    "VideoOverlayComponent",
    "VideoSurfaceComponent",
    "Rigidbody3DComponent",
    "PhysicsJoint3DComponent",
    "VehicleComponent",
    "RagdollComponent",
    "CharacterController3DComponent",
};

// Components whose Scene::OnComponentRemoved<T> specialization is HAND-WRITTEN in
// Scene.cpp because removal must release an external resource (a Jolt body /
// constraint / vehicle / ragdoll / character-controller, a Box2D body, an audio
// SoundGraph source, a video decode thread, a DetourCrowd agent slot) or drop
// cached runtime state (the SpringBone / NoiseAnimation state component). Every
// OTHER `struct *Component` gets a generated no-op `OLO_ON_COMPONENT_REMOVED_NOOP(T)`.
//
// See kComponentsCustomOnAdd for why this is its own set and how it self-checks
// (a missing specialization fails the OloEditor link via RemoveComponent<T>; a
// stray hand-written body collides with the generated no-op). `Skeleton` is again
// intentionally absent — not a `struct *Component`, so its no-op stays hand-written.
static const std::set<std::string> kComponentsCustomOnRemove = {
    "Rigidbody2DComponent",
    "Rigidbody3DComponent",
    "PhysicsJoint3DComponent",
    "VehicleComponent",
    "RagdollComponent",
    "CharacterController3DComponent",
    "AudioSoundGraphComponent",
    "VideoOverlayComponent",
    "VideoSurfaceComponent",
    "SpringBoneComponent",
    "NoiseAnimationComponent",
    "RetargetingComponent",
    "FootIKComponent",
    "LocomotionComponent",
    "TerrainComponent",
    "NavAgentComponent",
    // Issue #634: the live VM instance lives on the per-scene VisualScriptSystem,
    // keyed by entity UUID, so removing the component has to drop it explicitly.
    "VisualScriptComponent",
    // Issue #711: a generated LOD chain owns memory-only Mesh assets that nothing
    // else frees, so removal has to release them.
    "LODGroupComponent",
};

// Components that ARE all-trivial-fields (every data member is a primitive /
// small-int / glm::vec*/ivec*/quat/mat* / std::string / AssetHandle / UUID / enum /
// std::vector<one-of-those> — see SceneSerType, the CollectEnumTypes-driven enum
// check, and the std::vector handling in ParseComponentFields) yet are deliberately
// kept HAND-WRITTEN in SceneSerializer.cpp rather than auto-generated.
// The scene serialize/deserialize codegen (issue #380; AssetHandle/UUID added by
// the #451, enums by the #451 enum slice, glm-math + small-int +
// std::vector<primitive> by the #451 glm/vector slice, an all-trivial nested
// struct / std::vector<struct> — recursively — by the #451 nested-struct slice,
// Ref<T> of an Asset-derived T by the #451 Ref<T> slice, and a sortable-scalar
// std::unordered_set / a std::string-keyed std::unordered_map by the #451
// unordered_map/set slice) emits a block for every all-trivial component EXCEPT
// these; anything with a still-unhandled non-trivial field (Ref<T> of a
// non-asset type, std::array, a non-string-keyed map, a
// std::vector<Ref<T>> / vector-of-non-trivial-struct, or a non-public data member) is
// classified non-trivial by the parser and skipped automatically without an entry here.
//
// Each entry is a trivial component whose hand-written block does something the
// plain round-trip generator must NOT silently drop:
//   * SphereAreaLightComponent — REJECT-not-clamp semantics (keeps the constructor
//     default rather than clamping an out-of-bounds value), a different semantic
//     from OLO_SERIALIZE(Clamp) — see ComponentReflection.h's Clamp doc comment.
//   * DialogueComponent / PerceptionComponent / IKTargetComponent — deserialize
//     clamps / Sanitize()s float (or vector) ranges beyond what a per-field Clamp
//     annotation alone expresses; auto-generating would relax those guards.
//     (PerceptionComponent also intentionally does NOT restore its runtime-derived
//     fields — HasVisibleTarget / VisibleTarget / LastKnownPosition / … — on load.)
//     BuoyancyComponent / NoiseAnimationComponent / SpringBoneComponent /
//     SnowDeformerComponent / FogVolumeComponent / NavAgentComponent MIGRATED off
//     this set onto OLO_SERIALIZE(Clamp) — the last two, BuoyancyComponent and
//     NoiseAnimationComponent, by the vec3-Clamp follow-up slice (their
//     SanitizeVec3Clamped-equivalent bounds are now per-field
//     OLO_SERIALIZE(Clamp, Min=…, Max=…) annotations on the glm::vec3 members).
//   * ScriptComponent — serializes the C# ScriptField map owned by ScriptEngine,
//     not just its ClassName member (the parser only sees ClassName).
//   * VehicleComponent — MIGRATED off this set by issue #438 (the FWD/AWD
//     differential slice), the textbook Skip+Clamp migration: its runtime-only
//     m_RuntimeVehicleToken now carries OLO_SERIALIZE(Skip) and each authored
//     float carries the OLO_SERIALIZE(Clamp, Min=…, Max=…) range its SanitizeFloat
//     call used to enforce, so the generated block emits byte-identical YAML.
//   * Rigidbody3DComponent — (a) its enum is keyed "BodyType" not "Type" (the
//     m_-stripped default), so on-disk compatibility needs the hand-written key;
//     (b) the hand-written serializer deliberately omits m_LayerID, m_LockedAxes,
//     the MAX velocities, and the runtime-only m_RuntimeBodyToken — auto-gen would
//     persist all of them (the runtime token included). The INITIAL velocities are
//     no longer omitted: a scene that cannot author a moving body cannot express
//     "a vehicle already under way", so m_InitialLinearVelocity /
//     m_InitialAngularVelocity are now written and read (issue #438 follow-up).
//     Both default to zero, so pre-existing scenes are unaffected.
//   * StreamingVolumeComponent — (a) the runtime-only `IsLoaded` bool is omitted by
//     the hand-written serializer (auto-gen would persist it); (b) deserialize range-
//     clamps ActivationMode and the load/unload radii.
//   * FogVolumeComponent — deserialize delegates to a hand-written helper that
//     clamps the Shape enum (0..2), Priority (-100..100), and Sanitize()s extents /
//     color / density / falloff / blend-weight; auto-gen would relax those guards.
//   * UIButtonComponent / UISliderComponent — MIGRATED off this set in the #451
//     OLO_SERIALIZE(Skip) slice: their only reason to stay hand-written was a single
//     runtime-only field (m_State / m_IsDragging), now marked OLO_SERIALIZE(Skip) so
//     the generated block omits it while round-tripping every authored field. Left
//     here as a breadcrumb for the migration pattern; both are fully generated now.
//   * LightProbeVolumeComponent — (a) the runtime-only `m_Dirty` (set by property
//     setters, cleared by the bake) and editor-only `m_ShowDebugProbes` are omitted
//     by the hand-written serializer (now that glm::ivec3 m_Resolution is a
//     SceneSerType the parser sees it as all-trivial); (b) deserialize Sanitize()s
//     Spacing / Intensity, clamps Resolution to >= 1, and orders the bounds — auto-
//     gen would persist the runtime fields and relax those guards. (#451 glm slice.)
//   * NavAgentComponent — the hand-written serializer persists only the 7 authored
//     agent params (Radius … LockYAxis); m_TargetPosition / m_HasTarget / m_HasPath /
//     m_PathCorners / m_CurrentCornerIndex / m_CrowdAgentId are runtime pathfinding
//     state. Now that std::vector<glm::vec3> m_PathCorners is serializable the parser
//     sees it as all-trivial, so auto-gen would persist all the runtime state.
//     (#451 vector slice.)
//   * PhysicsJoint3DComponent — has a runtime-only `m_RuntimeConstraintToken` the
//     hand-written serializer omits, and its deserialize clamps/Sanitize()s dozens of
//     joint limits/spring params. Now that its enum + std::vector<glm::vec3> path
//     fields are serializable the parser sees it as all-trivial; auto-gen would
//     persist the runtime token and relax every clamp. (#451 glm/vector slice.)
//   * TagComponent — entity identity, hand-copied; not a normal sub-map.
//   * IDComponent — entity identity: its UUID is serialized once as the top-level
//     `Entity: <uuid>` line and re-applied via CreateEntityWithUUID on load, never
//     as a component sub-map. Now that UUID is a SceneSerType the parser sees it as
//     all-trivial, so it MUST be excluded here — auto-generating a block would emit
//     a bogus IDComponent sub-map AND call AddComponent<IDComponent> on an entity
//     that already has one (an EnTT double-add). The coverage test's kRuntimeOnly
//     set hides it from the existence check but does NOT guard this, so the
//     exclusion is the only safety net.
//   * PhaseComponent — animation phase runtime state (kRuntimeOnly in the
//     coverage test); its persistence is intentionally hand-managed.
//   * UIResolvedRectComponent — per-tick layout-resolved rect, never serialized.
//   * LODGroupComponent — the #451 nested-struct slice made its `LODGroup m_LODGroup`
//     member (a nested struct wrapping a std::vector<LODLevel> + Bias) serializable,
//     so the parser now sees the whole component as all-trivial. But the hand-written
//     serializer (a) FLATTENS the sub-struct — it emits top-level `Bias` / `Levels`
//     keys, not a nested `LODGroup:` sub-map, so auto-gen changes the on-disk format;
//     and (b) omits the runtime-baked `m_GeneratedLODHandles` vector that auto-gen
//     would persist. Kept hand-written for on-disk compatibility. (#451 nested slice.)
//   * NavMeshBoundsComponent — the #451 nested-struct slice made its
//     `std::vector<OffMeshLink> m_Links` (a vector of an all-trivial struct)
//     serializable → the parser sees it all-trivial. But deserialize SanitizeVec3()s
//     Min/Max, orders Min<=Max per axis, and drops links with non-finite endpoints /
//     clamps each link Radius — guards auto-gen would relax. Kept hand-written.
//     (#451 nested/vector-of-struct slice.)
//   * DialogueStateComponent — active dialogue progression (kRuntimeOnly in the
//     coverage test). The #451 nested-struct slice made its
//     `std::vector<DialogueChoice> m_AvailableChoices` serializable, flipping it to
//     all-trivial; it MUST be excluded so this per-tick runtime state is not written
//     into scene files (same blind-spot as IDComponent — it has no hand-written block,
//     so the disjointness test can't catch an unwanted auto-generation).
//   * NoiseAnimationStateComponent / SpringBoneStateComponent — per-tick runtime
//     simulation state (a `*StateComponent`; excluded from the AllComponents tuple as
//     runtime-derived). The #451 nested-struct slice made their nested `State` member
//     (Animation::NoiseAnimationState / Animation::SpringBoneState — the latter carries
//     std::vector<glm::vec3> position buffers) serializable, flipping them all-trivial.
//     Excluded so the runtime state is never persisted; like DialogueStateComponent
//     they have no hand-written block, so nothing else guards against the drift.
//   * WorldTransformComponent — the composed parent-chain world matrix written every
//     tick by Scene::PropagateWorldTransforms() (issue #499). A single glm::mat4 is
//     all-trivial, so it MUST be excluded here (same no-hand-written-block blind spot
//     as DialogueStateComponent) or auto-gen would persist a purely-derived value that
//     gets recomputed from TransformComponent + RelationshipComponent next frame anyway.
//
// #1623 migrated Cinematic and the scene texture/font path keys to codegen.
// The mesh/model and sky/probe exclusions below still need custom load behavior.
//
// DISJOINTNESS is guarded by ComponentSerializerCoverageTest: a component must be
// handled by EXACTLY ONE of the generated .inl or the hand-written serializer —
// listing one here while ALSO leaving (or removing) its hand-written block is a
// loud test failure, never a silent double-emit / drop.
static const std::set<std::string> kComponentsCustomSerialize = {
    // --- Kept hand-written despite carrying OLO_SERIALIZE(Skip) on their runtime fields
    //     (added by the cpp26-reflection experiment, experiments/cpp26-reflection/). Skip
    //     drops those runtime fields from the trivial-classification, which made the
    //     *remaining* authored fields look all-trivial and would flip each of these from
    //     hand-written to auto-generated — a double-emit with the existing hand-written
    //     block (caught by ComponentSerializerCoverage.NoComponentIsBothHandWrittenAndGenerated).
    //     Each stays hand-written because its serializer encodes something the plain
    //     generated round-trip can't reproduce: an enum-keyed field / Ref<Asset> handle key
    //     (Rigidbody2D BodyType, the AI asset handles), a load-time clamp or Sanitize, a
    //     runtime-token omission, or an exact on-disk shape existing scenes were saved with.
    //     Skip still correctly drops the runtime fields from MCP + the reflection serializer;
    //     it just must not change what the shipping scene serializer emits. Verified by running
    //     this tool on master's headers vs the annotated headers and diffing: with these 15
    //     excluded, every serializer .inl (text + binary) is byte-identical to the pre-annotation
    //     output — only the MCP registry drops the runtime fields, which is the intended Skip
    //     behavior (McpFieldRegistry.SkipAnnotatedRuntimeFieldsAreNotWritable).
    "AudioListenerComponent",
    "AudioSoundGraphComponent",
    "BehaviorTreeComponent",
    "BoxCollider2DComponent",
    "CircleCollider2DComponent",
    "FoliageComponent",
    "GoapAgentComponent",
    "MorphTargetComponent",
    "RagdollComponent",
    "Rigidbody2DComponent",
    "StateMachineComponent",
    "TerrainComponent",
    "VideoOverlayComponent",
    "VideoSurfaceComponent",
    "WaterComponent",
    "DialogueComponent",
    "DialogueStateComponent",
    "IDComponent",
    "IKTargetComponent",
    // InstancedMeshComponent was NON-trivial (its runtime MergedCache sub-object was an
    // unrecognised type) until that field was tagged OLO_SERIALIZE(Skip) for the MCP
    // sub-object slice, which removed the last blocker and flipped it trivial. Its
    // hand-written block stays: it must keep the exact on-disk shape existing scenes
    // (InstancingDemo.olo) were saved with. Without this entry the component is emitted
    // AND hand-written — a double AddComponent on load, which is an entt "Slot not
    // available" abort, caught by ComponentSerializerCoverage.NoComponentIsBothHandWrittenAndGenerated.
    "InstancedMeshComponent",
    "LODGroupComponent",
    // Orders BoundsMin and BoundsMax per axis, and floors the integer probe resolution.
    "LightProbeVolumeComponent",
    "MeshComponent",
    "ModelComponent",
    // Orders Min and Max per axis and rejects malformed off-mesh links.
    "NavMeshBoundsComponent",
    "NoiseAnimationStateComponent",
    "PerceptionComponent",
    "PhaseComponent",
    // Preserves JointType and validates sentinel-valued limits and path control points.
    "PhysicsJoint3DComponent",
    "FootIKStateComponent",
    "LocomotionStateComponent",
    "ProceduralSkyComponent",
    // A loaded probe must request a rebake; the generated reader has no post-load hook.
    // Keep the resolution clamp and the blend-distance and intensity rejection with it.
    "ReflectionProbeComponent",
    "RetargetingStateComponent",
    "Rigidbody3DComponent",
    "ScriptComponent",
    "SphereAreaLightComponent",
    "SpringBoneStateComponent",
    "StarNestSkyComponent",
    // Enforces UnloadRadius >= LoadRadius + 1 to preserve streaming hysteresis.
    "StreamingVolumeComponent",
    "TagComponent",
    "UIResolvedRectComponent",
    "WorldTransformComponent",
};

// Collect the name of every `struct *Component` *definition* under the scan dir.
// This is the input to the generated AllComponents tuple — independent of the
// OLO_PROPERTY scan above, since most components have no scripting properties.
//
// Discrimination rules are kept deliberately close to ComponentTupleCoverageTest
// (which guards the output) so the two agree:
//   * definitions only — a `struct Foo;` forward declaration (the line contains
//     a ';') is skipped; only the brace-opening definition counts.
//   * line- and block-comments are stripped first, so a `// struct FooComponent`
//     mention or a commented-out struct is never collected.
//   * the type name must end in "Component".
//
// The per-line rule lives in ComponentDefinitionOnLine so that module mode (issue
// #1731), which also needs to know WHERE each definition sits, applies exactly the
// rule engine mode does and the two can never disagree on what a component is.

// The `*Component` type a line defines, or an empty string. `trimmed` is one source
// line, trimmed, with block comments already stripped.
static std::string ComponentDefinitionOnLine(const std::string& trimmed)
{
    if (trimmed.empty())
        return {};
    // Whole-line comment — ignore (block comments already stripped above).
    if (trimmed.starts_with("//"))
        return {};
    if (!trimmed.starts_with("struct ") && !trimmed.starts_with("class "))
        return {};
    // Skip forward declarations / semicolon-only declarations (`struct
    // Foo;`) — they have a ';' and never open a body. A definition that
    // opens a body ('{') on this line is kept even when it's a one-liner
    // like `struct MarkerComponent {};` (a valid empty/tag component); a
    // multi-line definition opens its body on a later line, so the line
    // here has neither ';' nor '{' and is kept too. The skip therefore
    // fires only for a ';' with no brace on the same line.
    if (trimmed.find('{') == std::string::npos && trimmed.find(';') != std::string::npos)
        return {};

    // The type name is the identifier just before the base-class list or
    // body. Scan the tokens between the keyword and the first ':' or '{'
    // and take the one ending in "Component". Picking by suffix (rather
    // than grabbing the first token after "struct") tolerates leading
    // specifiers/attributes — `struct alignas(16) FooComponent`,
    // `struct [[deprecated]] BarComponent` — which would otherwise be
    // *silently* dropped from the tuple. Requiring a non-empty prefix
    // before "Component" matches the guard test's `\w+Component` regex
    // ("Component" alone or "ComponentGroup" won't pass).
    constexpr std::string_view kSuffix = "Component";
    auto bodyPos = trimmed.find_first_of(":{");
    std::string head = (bodyPos == std::string::npos) ? trimmed : trimmed.substr(0, bodyPos);
    std::istringstream tokenStream(head);
    std::string token;
    std::string name;
    while (tokenStream >> token)
    {
        if (token.size() > kSuffix.size() && token.ends_with(kSuffix))
            name = token;
    }
    return name;
}

static std::set<std::string> CollectComponentStructs(const fs::path& scanDir)
{
    std::set<std::string> names;

    for (auto const& headerPath : ScannedHeaders(scanDir))
    {
        std::ifstream file(headerPath);
        if (!file.is_open())
            continue;

        bool inBlockComment = false;
        std::string line;
        while (std::getline(file, line))
        {
            std::string trimmed = Trim(StripBlockComments(Trim(line), inBlockComment));
            if (std::string name = ComponentDefinitionOnLine(trimmed); !name.empty())
                names.insert(std::move(name));
        }
    }

    return names;
}

// ─── AllComponents Tuple Emitter ─────────────────────────────────────────────────

static void EmitAllComponentsTuple(std::ostream& out, const std::set<std::string>& componentNames)
{
    out << "// Auto-generated by OloHeaderTool — DO NOT EDIT MANUALLY\n";
    out << "// Re-generate with: cmake --build build --target GenerateBindings\n";
    out << "//\n";
    out << "// The AllComponents type list iterated by Scene::CopyComponent / prefab\n";
    out << "// instantiation and ScriptGlue's C# HasComponent<T>() registration. One entry\n";
    out << "// per `struct *Component` definition under OloEngine/src, minus the entity-\n";
    out << "// identity / runtime-derived components the generator excludes (kept in sync\n";
    out << "// with ComponentTupleCoverageTest::kNotInTuple). Entries are alphabetical;\n";
    out << "// tuple order is irrelevant to copy / registration correctness.\n";
    out << "//\n";
    out << "// Included at namespace scope from Scene/Components.h, immediately after the\n";
    out << "// ComponentGroup<> template and every component definition.\n\n";

    out << "using AllComponents = ComponentGroup<\n";
    bool first = true;
    for (auto const& name : componentNames)
    {
        if (kComponentsNotInTuple.contains(name))
            continue;
        if (!first)
            out << ",\n";
        out << "    " << name;
        first = false;
    }
    out << ">;\n";
}

static void EmitComponentTypeVisitor(std::ostream& out, const std::set<std::string>& componentNames)
{
    out << "// Auto-generated by OloHeaderTool — DO NOT EDIT MANUALLY\n";
    out << "// Re-generate with: cmake --build build --target GenerateBindings\n";
    out << "//\n// Canonical type names for structural automation. Unlike AllComponents, this\n";
    out << "// visits identity and runtime-only types too, so discovery explains refusals.\n";
    out << "// The boolean says whether the type participates in authored scene copying.\n";
    out << "// Visiting types never constructs component instances.\n";
    out << "template<typename Visitor>\n";
    out << "void VisitComponentTypes(Visitor&& visitor)\n{\n";
    for (const auto& name : componentNames)
    {
        out << "    visitor.template operator()<" << name << ", "
            << (kComponentsNotInTuple.contains(name) ? "false" : "true")
            << ">(\"" << name << "\");\n";
    }
    out << "}\n";
}

// ─── Save-Game Capture / Restore List Emitters ───────────────────────────────────

// Shared doc header for both save-game list files. `verb` is the human label for
// what the file does ("capture" / "restore"); `macro` names the macro the caller
// must have in scope at the #include site.
static void EmitSaveGameListHeader(std::ostream& out, const char* verb, const char* macro)
{
    out << "// Auto-generated by OloHeaderTool — DO NOT EDIT MANUALLY\n";
    out << "// Re-generate with: cmake --build build --target GenerateBindings\n";
    out << "//\n";
    out << "// The per-entity save-game " << verb << " list — one " << macro << "(...)\n";
    out << "// per `struct *Component` definition under OloEngine/src that has a\n";
    out << "// SaveGameComponentSerializer::Serialize() overload (i.e. minus the\n";
    out << "// generator's kComponentsNotInSaveGame exclusion set). #include'd inside\n";
    out << "// SaveGameSerializer.cpp where " << macro << " and the entity/archive\n";
    out << "// locals are in scope. Entries are alphabetical; per-entity order is\n";
    out << "// irrelevant — capture writes a typeHash per block and restore matches\n";
    out << "// each block by hash, so neither path depends on list order.\n";
    out << "//\n";
    out << "// A component missing from these lists is silently dropped from every\n";
    out << "// save-game (it round-trips through scene YAML but vanishes through\n";
    out << "// save-games). Guarded by SaveGameComponentSerializerCoverageTest.\n\n";
}

// SAVE_COMPONENT(Name, entity, writer); — the capture loop in CaptureSceneState.
static void EmitSaveGameCaptureList(std::ostream& out, const std::set<std::string>& componentNames)
{
    EmitSaveGameListHeader(out, "capture", "SAVE_COMPONENT");
    for (auto const& name : componentNames)
    {
        if (kComponentsNotInSaveGame.contains(name))
            continue;
        out << "SAVE_COMPONENT(" << name << ", entity, writer);\n";
    }
}

// TRY_LOAD_COMPONENT(Name); — the restore matcher in DeserializeEntitiesInto.
static void EmitSaveGameRestoreList(std::ostream& out, const std::set<std::string>& componentNames)
{
    EmitSaveGameListHeader(out, "restore", "TRY_LOAD_COMPONENT");
    for (auto const& name : componentNames)
    {
        if (kComponentsNotInSaveGame.contains(name))
            continue;
        out << "TRY_LOAD_COMPONENT(" << name << ");\n";
    }
}

// ─── Scene OnComponent{Added,Removed} No-op List Emitters ─────────────────────

// Shared doc header for both Scene handler no-op files. `verb` is the callback
// ("Added" / "Removed"); `macro` names the macro the caller must have in scope at
// the #include site; `customSet` is the name of the exclusion set in this file.
static void EmitHandlerNoopHeader(std::ostream& out, const char* verb, const char* macro, const char* customSet)
{
    out << "// Auto-generated by OloHeaderTool — DO NOT EDIT MANUALLY\n";
    out << "// Re-generate with: cmake --build build --target GenerateBindings\n";
    out << "//\n";
    out << "// One " << macro << "(T) per `struct *Component` definition under\n";
    out << "// OloEngine/src whose Scene::OnComponent" << verb << "<T> is a pure no-op\n";
    out << "// (i.e. minus the generator's " << customSet << " exclusion set — the\n";
    out << "// components whose " << verb << " callback is hand-written in Scene.cpp because\n";
    out << "// it does real work). #include'd inside Scene.cpp where " << macro << "\n";
    out << "// is defined and the OloEngine namespace is open. Entries are alphabetical;\n";
    out << "// specialization order is irrelevant (the primary template is declaration-only).\n";
    out << "//\n";
    out << "// A component added/removed via Add/RemoveComponent<T>() with no specialization\n";
    out << "// is a link error (engine for add, OloEditor for remove) — this list is what\n";
    out << "// keeps every component linkable. Guarded by ComponentHandlerCoverageTest.\n";
    out << "// `Skeleton` is deliberately absent (not a `struct *Component`); its no-op\n";
    out << "// stays hand-written in Scene.cpp.\n\n";
}

// OLO_ON_COMPONENT_ADDED_NOOP(Name) — the empty-body add specializations.
static void EmitOnComponentAddedNoops(std::ostream& out, const std::set<std::string>& componentNames)
{
    EmitHandlerNoopHeader(out, "Added", "OLO_ON_COMPONENT_ADDED_NOOP", "kComponentsCustomOnAdd");
    for (auto const& name : componentNames)
    {
        if (kComponentsCustomOnAdd.contains(name))
            continue;
        out << "OLO_ON_COMPONENT_ADDED_NOOP(" << name << ")\n";
    }
}

// OLO_ON_COMPONENT_REMOVED_NOOP(Name) — the empty-body remove specializations.
static void EmitOnComponentRemovedNoops(std::ostream& out, const std::set<std::string>& componentNames)
{
    EmitHandlerNoopHeader(out, "Removed", "OLO_ON_COMPONENT_REMOVED_NOOP", "kComponentsCustomOnRemove");
    for (auto const& name : componentNames)
    {
        if (kComponentsCustomOnRemove.contains(name))
            continue;
        out << "OLO_ON_COMPONENT_REMOVED_NOOP(" << name << ")\n";
    }
}

// ─── Scene Serializer Serialize/Deserialize Block Emitters ────────────────────

// Shared doc header for the two scene-serializer generated files. `verb` is the
// human label ("serialize" / "deserialize"); `func` names the SceneSerializer.cpp
// member function the file is #include'd into; `locals` documents the in-scope
// locals the generated code references.
static void EmitSceneSerializerHeader(std::ostream& out, const char* verb, const char* func, const char* locals)
{
    out << "// Auto-generated by OloHeaderTool — DO NOT EDIT MANUALLY\n";
    out << "// Re-generate with: cmake --build build --target GenerateBindings\n";
    out << "//\n";
    out << "// Per-component scene-YAML " << verb << " blocks — one block per\n";
    out << "// `struct *Component` whose every data member is a primitive / small-int /\n";
    out << "// glm::vec*/ivec*/quat/mat* / std::string / AssetHandle / enum / Ref<T> of an\n";
    out << "// Asset-derived T, an all-trivial nested struct, a std::vector of one of those,\n";
    out << "// a std::unordered_set of a sortable trivial scalar, or a std::string-keyed\n";
    out << "// std::unordered_map (the generator's SceneSerType plus the enum-type,\n";
    out << "// Ref<T>/CollectAssetTypes, nested-struct, std::vector, and unordered_set/map\n";
    out << "// handling), minus the kComponentsCustomSerialize exclusion set (trivial\n";
    out << "// components deliberately kept hand-written). A component with any still-\n";
    out << "// unhandled non-trivial field (Ref<T> of a non-asset type, std::array, a\n";
    out << "// non-string-keyed map, a vector-of-non-trivial-struct, or a non-public member)\n";
    out << "// is classified non-trivial and stays hand-written.\n";
    out << "//\n";
    out << "// #include'd inside SceneSerializer::" << func << ", where " << locals << "\n";
    out << "// are in scope. Floats are validated with std::isfinite via TryReadFiniteF32 /\n";
    out << "// the glm Decode helpers (NaN/Inf in YAML keeps the constructor default). A\n";
    out << "// field annotated OLO_SERIALIZE(Clamp, Min=…, Max=…) additionally ranges a\n";
    out << "// successfully-read scalar value into [Min, Max] (issue #451).\n";
    out << "//\n";
    out << "// Each component is handled by EXACTLY ONE of this file or the hand-written\n";
    out << "// serializer — ComponentSerializerCoverageTest fails loudly on a drop or a\n";
    out << "// double-emit, so a new trivial component is auto-serialized and a new complex\n";
    out << "// one fails the coverage test until hand-written.\n\n";
}

// The streamed write expression for a single trivial value `expr` of PropType `t`.
// Used for both scalar field writes and per-element writes inside a std::vector
// sequence. AssetHandle / enum / small-int need a cast (no/ wrong YAML::Emitter
// overload); everything else streams directly via an existing Emitter<< overload.
static std::string SceneWriteExpr(PropType t, const std::string& expr)
{
    switch (t)
    {
        case PropType::AssetHandle:
            return "static_cast<u64>(" + expr + ")";
        case PropType::Enum:
            return "static_cast<int>(" + expr + ")";
        case PropType::SmallUInt:
            return "static_cast<u32>(" + expr + ")";
        case PropType::SmallInt:
            return "static_cast<i32>(" + expr + ")";
        case PropType::FString:
            return expr + ".ToStdString()";
        default:
            return expr;
    }
}

// Shared clamp-expression assembler behind ApplyClamp/ApplyVectorClamp: given the
// clamp-function namespace prefix ("std::" or "glm::") and the ALREADY-WRAPPED
// Min/Max bound expressions (a scalar static_cast for ApplyClamp, a glm::vec3(...)
// broadcast for ApplyVectorClamp), assembles the same both-bounds -> clamp /
// one-sided -> max/min / neither -> unchanged branching (issue #451's Clamp
// annotation: both bounds given -> clamp, one bound given -> max/min, neither
// given -> returns `expr` unchanged — ParseComponentFields never produces this
// last case since Clamp requires at least one of Min/Max, but the no-op fallback
// keeps the callers safe to call unconditionally once they've checked f.hasClamp).
static std::string AssembleClampExpr(const std::string& expr, const std::string& ns,
                                     const std::optional<std::string>& wrappedMin,
                                     const std::optional<std::string>& wrappedMax)
{
    if (wrappedMin && wrappedMax)
        return ns + "clamp(" + expr + ", " + *wrappedMin + ", " + *wrappedMax + ")";
    if (wrappedMin)
        return ns + "max(" + expr + ", " + *wrappedMin + ")";
    if (wrappedMax)
        return ns + "min(" + expr + ", " + *wrappedMax + ")";
    return expr;
}

// Wrap a deserialize value expression `expr` (already of type `castType`, e.g.
// "f32" / "i32" / "decltype(lhs)") in a range clamp per the field's Clamp
// annotation (issue #451): each bound is cast to the field's own type, so
// `Min = 0` is fine on a float field.
static std::string ApplyClamp(const std::string& expr, const std::string& castType, const SerField& f)
{
    std::optional<std::string> wrappedMin, wrappedMax;
    if (f.clampMin)
        wrappedMin = "static_cast<" + castType + ">(" + *f.clampMin + ")";
    if (f.clampMax)
        wrappedMax = "static_cast<" + castType + ">(" + *f.clampMax + ")";
    return AssembleClampExpr(expr, "std::", wrappedMin, wrappedMax);
}

// Build the in-range test for a field's Reject annotation (issue #451's Reject
// slice): `v` is the already-read value of type `castType`. Bounds are cast to
// the field's own type exactly as ApplyClamp does, so `Min = 0` on a float field
// compares as 0.0f rather than promoting the field to int. The emitters use this
// as an if-condition and simply DON'T assign when it fails, which is what leaves
// the constructor default in place.
static std::string RejectRangeCondition(const std::string& v, const std::string& castType, const SerField& f)
{
    std::string cond;
    if (f.clampMin)
        cond = v + " >= static_cast<" + castType + ">(" + *f.clampMin + ")";
    if (f.clampMax)
    {
        if (!cond.empty())
            cond += " && ";
        cond += v + " <= static_cast<" + castType + ">(" + *f.clampMax + ")";
    }
    // ParseComponentFields requires at least one bound, so `cond` is never empty
    // here; the fallback keeps the emitters safe to call unconditionally.
    return cond.empty() ? "true" : cond;
}

// Broadcast each bound over the vector. The YAML and binary decoders validate
// finiteness before the per-component clamp.
static std::string ApplyVectorClamp(const std::string& expr, const SerField& f)
{
    const std::string type = f.type == PropType::Vec3 ? "glm::vec3" : "glm::vec4";
    std::optional<std::string> wrappedMin, wrappedMax;
    if (f.clampMin)
        wrappedMin = type + "(" + *f.clampMin + ")";
    if (f.clampMax)
        wrappedMax = type + "(" + *f.clampMax + ")";
    return AssembleClampExpr(expr, "glm::", wrappedMin, wrappedMax);
}

// The element loop / temp variable base name for depth `d`. Depth 0 keeps the
// legacy names (`e`, `seqNode`) so the generated .inl for the pre-existing
// scalar/primitive-vector components is byte-for-byte unchanged; deeper nesting
// (introduced by the #451 nested-struct slice) suffixes the depth to stay unique
// and dodge -Wshadow across nested loops.
static std::string ElemVar(int depth)
{
    return depth == 0 ? "e" : "e" + std::to_string(depth);
}
static std::string SeqVar(int depth)
{
    return depth == 0 ? "seqNode" : "seqNode" + std::to_string(depth);
}

// Recursively emit the YAML writes for `fields` of a struct instance reached via
// `inst` (e.g. "comp", "comp.m_LODGroup", or an element loop var). A PropType::Struct
// member recurses: a scalar nested struct as a YAML sub-map, a std::vector<struct> as
// a sequence of sub-maps. `indent` is the leading whitespace; `depth` uniquifies the
// element loop variable across nesting levels.
static void EmitSerializeFields(std::ostream& out, const std::vector<SerField>& fields,
                                const std::string& inst, const std::string& indent, int depth)
{
    for (auto const& f : fields)
    {
        const std::string access = inst + "." + f.member;
        if (f.type == PropType::Struct)
        {
            if (f.isVector)
            {
                const std::string ev = ElemVar(depth);
                out << indent << "out << YAML::Key << \"" << f.key << "\" << YAML::Value << YAML::BeginSeq;\n";
                out << indent << "for (auto const& " << ev << " : " << access << ")\n";
                out << indent << "{\n";
                out << indent << "    out << YAML::BeginMap;\n";
                EmitSerializeFields(out, f.subFields, ev, indent + "    ", depth + 1);
                out << indent << "    out << YAML::EndMap;\n";
                out << indent << "}\n";
                out << indent << "out << YAML::EndSeq;\n";
            }
            else
            {
                // Scalar nested struct — a YAML sub-map keyed by the member name.
                out << indent << "out << YAML::Key << \"" << f.key << "\" << YAML::Value << YAML::BeginMap;\n";
                EmitSerializeFields(out, f.subFields, access, indent, depth);
                out << indent << "out << YAML::EndMap;\n";
            }
            continue;
        }
        // Ref<T> (issue #451 Ref<T> slice) — only serialize a non-null, actually
        // asset-manager-registered reference (GetHandle() != 0). A Ref constructed
        // directly (Ref<T>::Create(...), never registered with the asset manager)
        // has handle 0 and is deliberately left unpersisted — matches the
        // hand-written MeshComponent::m_MeshSource -> "MeshSourceHandle" idiom.
        if (f.type == PropType::Ref)
        {
            out << indent << "if (" << access << " && " << access << "->GetHandle() != 0)\n";
            out << indent << "    out << YAML::Key << \"" << f.key << "Handle\" << YAML::Value << static_cast<u64>("
                << access << "->GetHandle());\n";
            continue;
        }
        // std::unordered_set<E> (issue #451 unordered_map/set slice) — copy into a
        // temporary vector and sort it before emitting, so the YAML output is
        // deterministic (an unordered_set's iteration order is implementation-
        // defined and can vary run-to-run, which would otherwise break the
        // "serialize -> deserialize -> serialize produces identical YAML"
        // round-trip guarantee). AssetHandle elements sort via an explicit u64
        // cast — UUID has no operator< of its own, only an implicit conversion to
        // u64, same reasoning as SceneWriteExpr's own AssetHandle cast below —
        // every other IsSetEligiblePropType element has a native operator<.
        if (f.isSet)
        {
            const std::string sorted = "sorted" + std::to_string(depth);
            out << indent << "{\n";
            out << indent << "    std::vector<decltype(" << access << ")::value_type> " << sorted << "("
                << access << ".begin(), " << access << ".end());\n";
            if (f.type == PropType::AssetHandle)
            {
                out << indent << "    std::ranges::sort(" << sorted
                    << ", [](auto const& lhs, auto const& rhs) { return static_cast<u64>(lhs) < static_cast<u64>(rhs); });\n";
            }
            else
            {
                out << indent << "    std::ranges::sort(" << sorted << ");\n";
            }
            out << indent << "    out << YAML::Key << \"" << f.key << "\" << YAML::Value << YAML::BeginSeq;\n";
            out << indent << "    for (auto const& " << ElemVar(depth) << " : " << sorted << ")\n";
            out << indent << "        out << " << SceneWriteExpr(f.type, ElemVar(depth)) << ";\n";
            out << indent << "    out << YAML::EndSeq;\n";
            out << indent << "}\n";
            continue;
        }
        // std::unordered_map<std::string, V> (issue #451 unordered_map/set slice)
        // — sorted by key for the same determinism reason as std::unordered_set
        // above. Emitted as a genuine YAML mapping (not a sequence of pairs) —
        // matches the on-disk shape of every hand-written string-keyed map in
        // this codebase (e.g. MorphTargetComponent::Weights).
        if (f.isMap)
        {
            const std::string keys = "keys" + std::to_string(depth);
            const std::string entry = "entry" + std::to_string(depth);
            const std::string k = "k" + std::to_string(depth);
            out << indent << "{\n";
            out << indent << "    std::vector<std::string> " << keys << ";\n";
            out << indent << "    " << keys << ".reserve(" << access << ".size());\n";
            out << indent << "    for (auto const& " << entry << " : " << access << ")\n";
            out << indent << "        " << keys << ".push_back(" << entry << ".first);\n";
            out << indent << "    std::ranges::sort(" << keys << ");\n";
            out << indent << "    out << YAML::Key << \"" << f.key << "\" << YAML::Value << YAML::BeginMap;\n";
            out << indent << "    for (auto const& " << k << " : " << keys << ")\n";
            out << indent << "        out << YAML::Key << " << k << " << YAML::Value << "
                << SceneWriteExpr(f.type, access + ".at(" + k + ")") << ";\n";
            out << indent << "    out << YAML::EndMap;\n";
            out << indent << "}\n";
            continue;
        }
        // std::vector<E> of a trivial element — a YAML sequence. Each element uses the
        // same per-value write expression (cast for handle/enum/small-int) as a scalar.
        if (f.isVector)
        {
            const std::string ev = ElemVar(depth);
            out << indent << "out << YAML::Key << \"" << f.key << "\" << YAML::Value << YAML::BeginSeq;\n";
            out << indent << "for (auto const& " << ev << " : " << access << ")\n";
            out << indent << "    out << " << SceneWriteExpr(f.type, ev) << ";\n";
            out << indent << "out << YAML::EndSeq;\n";
            continue;
        }
        // AssetHandle / UUID has an implicit operator u64() but YAML::Emitter has no
        // UUID overload, so emit the explicit u64 cast (matches every existing
        // hand-written AssetHandle block). Enum / u8 / u16 likewise need a cast (no /
        // wrong Emitter overload) — SceneWriteExpr encapsulates the per-type choice,
        // everything else streams directly via an existing Emitter<< overload.
        out << indent << "out << YAML::Key << \"" << f.key << "\" << YAML::Value << "
            << SceneWriteExpr(f.type, access) << ";\n";
    }
}

// Recursively emit the YAML reads for `fields` into a struct instance reached via
// `inst`, from the YAML node `node`. Mirrors EmitSerializeFields: a scalar nested
// struct reads from its sub-map; a std::vector<struct> rebuilds each element from a
// sub-map. Floats are finiteness-validated; a missing key keeps the constructor
// default (the instance was default-constructed by AddComponent / value_type{}).
static void EmitDeserializeFields(std::ostream& out, const std::vector<SerField>& fields,
                                  const std::string& inst, const std::string& node,
                                  const std::string& indent, int depth)
{
    for (auto const& f : fields)
    {
        const std::string lhs = inst + "." + f.member;
        const char* elementType = f.isTArray ? "ElementType" : "value_type";
        const char* clearMethod = f.isTArray ? "Empty" : "clear";
        const char* appendMethod = f.isTArray ? "Add" : "push_back";
        const std::string key = node + "[\"" + f.key + "\"]";
        if (f.type == PropType::Struct)
        {
            if (f.isVector)
            {
                // Rebuild the sequence element-by-element. A missing / non-sequence
                // node keeps the constructor-default vector (.clear() is inside the
                // IsSequence guard). Each element is a fresh default-constructed
                // value_type populated from its sub-map, then appended.
                const std::string sv = SeqVar(depth);
                const std::string el = ElemVar(depth);
                const std::string tmp = "tmp" + std::to_string(depth);
                out << indent << "if (auto " << sv << " = " << key << "; " << sv << " && " << sv << ".IsSequence())\n";
                out << indent << "{\n";
                out << indent << "    " << lhs << "." << clearMethod << "();\n";
                out << indent << "    for (auto const& " << el << " : " << sv << ")\n";
                out << indent << "    {\n";
                out << indent << "        decltype(" << lhs << ")::" << elementType << " " << tmp << "{};\n";
                EmitDeserializeFields(out, f.subFields, tmp, el, indent + "        ", depth + 1);
                out << indent << "        " << lhs << "." << appendMethod << "(" << tmp << ");\n";
                out << indent << "    }\n";
                out << indent << "}\n";
            }
            else
            {
                // Scalar nested struct — read its members from the sub-map if present.
                const std::string sn = "sub" + std::to_string(depth);
                out << indent << "if (auto " << sn << " = " << key << "; " << sn << ")\n";
                out << indent << "{\n";
                EmitDeserializeFields(out, f.subFields, lhs, sn, indent + "    ", depth + 1);
                out << indent << "}\n";
            }
            continue;
        }
        // Keep the default for an empty handle. A failed resolution is recorded
        // by the loader so the sidecar cannot persist a fallback in its place.
        if (f.type == PropType::Ref)
        {
            const std::string handleKey = node + "[\"" + f.key + "Handle\"]";
            out << indent << "if (auto h" << depth << " = " << handleKey << "; h" << depth << ")\n";
            out << indent << "    RestoreSceneAssetReference(" << lhs << ", h" << depth << ".as<u64>(0)";
            if (f.textureSRGB)
                out << (*f.textureSRGB ? ", true" : ", false");
            out << ");\n";
            continue;
        }
        // std::unordered_set<E> (issue #451 unordered_map/set slice) — rebuild the
        // set element-by-element, same validation as std::vector<E> below (an
        // IsSetEligiblePropType element is never Float, so there is no
        // TryReadFiniteF32 branch here — every eligible type goes through the
        // Enum int-decode or the generic YAML::convert<> path).
        if (f.isSet)
        {
            const std::string sv = SeqVar(depth);
            const std::string el = ElemVar(depth);
            out << indent << "if (auto " << sv << " = " << key << "; " << sv << " && " << sv << ".IsSequence())\n";
            out << indent << "{\n";
            out << indent << "    " << lhs << "." << clearMethod << "();\n";
            out << indent << "    for (auto const& " << el << " : " << sv << ")\n";
            if (f.type == PropType::Enum)
            {
                out << indent << "        if (int ev; ::YAML::convert<int>::decode(" << el << ", ev))\n";
                out << indent << "            " << lhs << ".insert(static_cast<decltype(" << lhs
                    << ")::" << elementType << ">(ev));\n";
            }
            else
            {
                out << indent << "        if (decltype(" << lhs << ")::" << elementType << " v{}; ::YAML::convert<decltype("
                    << lhs << ")::" << elementType << ">::decode(" << el << ", v))\n";
                out << indent << "            " << lhs << ".insert(v);\n";
            }
            out << indent << "}\n";
            continue;
        }
        // std::unordered_map<std::string, V> (issue #451 unordered_map/set slice)
        // — rebuild the map entry-by-entry from the YAML mapping. A missing /
        // non-map node leaves the map at its default (.clear() is inside the
        // IsMap guard). Mirrors the vector-element decode (Float / Enum / generic
        // YAML::convert<>), reading each entry's key via entry.first and value via
        // entry.second (the standard yaml-cpp map-iteration shape already used by
        // the hand-written ItemInstance::CustomData blocks in this file).
        if (f.isMap)
        {
            const std::string mn = "mapNode" + std::to_string(depth);
            const std::string entry = "entry" + std::to_string(depth);
            out << indent << "if (auto " << mn << " = " << key << "; " << mn << " && " << mn << ".IsMap())\n";
            out << indent << "{\n";
            out << indent << "    " << lhs << "." << clearMethod << "();\n";
            out << indent << "    for (auto const& " << entry << " : " << mn << ")\n";
            out << indent << "    {\n";
            out << indent << "        const std::string k" << depth << " = " << entry << ".first.as<std::string>();\n";
            if (f.type == PropType::Float)
            {
                out << indent << "        if (f32 v; ::OloEngine::YAMLUtils::TryReadFiniteF32(" << entry
                    << ".second, v))\n";
                out << indent << "            " << lhs << "[k" << depth << "] = v;\n";
            }
            else if (f.type == PropType::Enum)
            {
                out << indent << "        if (int ev; ::YAML::convert<int>::decode(" << entry << ".second, ev))\n";
                out << indent << "            " << lhs << "[k" << depth << "] = static_cast<decltype(" << lhs
                    << ")::mapped_type>(ev);\n";
            }
            else if (f.type == PropType::FString)
            {
                out << indent << "        if (std::string v; ::YAML::convert<std::string>::decode(" << entry << ".second, v))\n";
                out << indent << "            " << lhs << "[k" << depth << "] = v;\n";
            }
            else
            {
                out << indent << "        if (decltype(" << lhs << ")::mapped_type v{}; ::YAML::convert<decltype("
                    << lhs << ")::mapped_type>::decode(" << entry << ".second, v))\n";
                out << indent << "            " << lhs << "[k" << depth << "] = v;\n";
            }
            out << indent << "    }\n";
            out << indent << "}\n";
            continue;
        }
        // std::vector<E> of a trivial element — rebuild the sequence element-by-element.
        // A missing key / non-sequence node leaves the vector at its default (.clear()
        // is inside the IsSequence guard, matching the scalar path's keep-default-on-
        // absent). Each element is validated: floats via TryReadFiniteF32, enums via an
        // int decode, everything else via the element type's YAML::convert<> (the glm
        // Decode helpers finiteness-validate); a malformed element is dropped, not
        // pushed as garbage. decltype(lhs)::value_type spells the element type without
        // tracking it textually (robust to nested enums / type aliases).
        if (f.isVector)
        {
            const std::string sv = SeqVar(depth);
            const std::string el = ElemVar(depth);
            out << indent << "if (auto " << sv << " = " << key << "; " << sv << " && " << sv << ".IsSequence())\n";
            out << indent << "{\n";
            out << indent << "    " << lhs << "." << clearMethod << "();\n";
            out << indent << "    for (auto const& " << el << " : " << sv << ")\n";
            if (f.type == PropType::Float)
            {
                out << indent << "        if (f32 v; ::OloEngine::YAMLUtils::TryReadFiniteF32(" << el << ", v))\n";
                out << indent << "            " << lhs << "." << appendMethod << "(v);\n";
            }
            else if (f.type == PropType::Enum)
            {
                out << indent << "        if (int ev; ::YAML::convert<int>::decode(" << el << ", ev))\n";
                out << indent << "            " << lhs << "." << appendMethod << "(static_cast<decltype(" << lhs
                    << ")::" << elementType << ">(ev));\n";
            }
            else if (f.type == PropType::FString)
            {
                out << indent << "        if (std::string v; ::YAML::convert<std::string>::decode(" << el << ", v))\n";
                out << indent << "            " << lhs << "." << appendMethod << "(v);\n";
            }
            else
            {
                out << indent << "        if (decltype(" << lhs << ")::" << elementType << " v{}; ::YAML::convert<decltype("
                    << lhs << ")::" << elementType << ">::decode(" << el << ", v))\n";
                out << indent << "            " << lhs << "." << appendMethod << "(v);\n";
            }
            out << indent << "}\n";
            continue;
        }
        switch (f.type)
        {
            case PropType::Float:
                // Validate finiteness; NaN/Inf or a missing key keeps the default. A
                // Clamp annotation (issue #451) additionally ranges a finite read value
                // — mirrors the hand-written SanitizeFloat idiom, which only clamps the
                // successfully-read value and otherwise leaves the (already in-range)
                // default alone.
                out << indent << "if (f32 v; ::OloEngine::YAMLUtils::TryReadFiniteF32(" << key << ", v)"
                    << (f.hasReject ? " && " + RejectRangeCondition("v", "f32", f) : "") << ")\n";
                out << indent << "    " << lhs << " = " << (f.hasClamp ? ApplyClamp("v", "f32", f) : "v") << ";\n";
                break;
            case PropType::Vec2:
                out << indent << lhs << " = " << key << ".as<glm::vec2>(" << lhs << ");\n";
                break;
            case PropType::Vec3:
                // A Clamp annotation (issue #451's vec3-Clamp slice) ranges each
                // component of the decoded value into [Min, Max] AFTER the finite-
                // validated read — mirrors the hand-written SanitizeVec3Clamped
                // idiom (component-wise fallback-then-clamp), applied here as a
                // separate clamp step on top of DecodeVec3's whole-vector fallback.
                out << indent << lhs << " = " << key << ".as<glm::vec3>(" << lhs << ");\n";
                if (f.hasClamp)
                    out << indent << lhs << " = " << ApplyVectorClamp(lhs, f) << ";\n";
                break;
            case PropType::Vec4:
                out << indent << lhs << " = " << key << ".as<glm::vec4>(" << lhs << ");\n";
                if (f.hasClamp)
                    out << indent << lhs << " = " << ApplyVectorClamp(lhs, f) << ";\n";
                break;
            case PropType::IVec2:
                out << indent << lhs << " = " << key << ".as<glm::ivec2>(" << lhs << ");\n";
                break;
            case PropType::IVec3:
                out << indent << lhs << " = " << key << ".as<glm::ivec3>(" << lhs << ");\n";
                break;
            case PropType::IVec4:
                out << indent << lhs << " = " << key << ".as<glm::ivec4>(" << lhs << ");\n";
                break;
            case PropType::Quat:
                // DecodeQuat finiteness-validates all four components; NaN/Inf or a
                // missing key keeps the default. Decode does NOT normalize.
                out << indent << lhs << " = " << key << ".as<glm::quat>(" << lhs << ");\n";
                break;
            case PropType::Mat3:
                out << indent << lhs << " = " << key << ".as<glm::mat3>(" << lhs << ");\n";
                break;
            case PropType::Mat4:
                out << indent << lhs << " = " << key << ".as<glm::mat4>(" << lhs << ");\n";
                break;
            case PropType::Bool:
                out << indent << lhs << " = " << key << ".as<bool>(" << lhs << ");\n";
                break;
            case PropType::Int:
                if (f.hasReject)
                {
                    out << indent << "if (const i32 v = " << key << ".as<i32>(" << lhs << "); "
                        << RejectRangeCondition("v", "i32", f) << ")\n";
                    out << indent << "    " << lhs << " = v;\n";
                    break;
                }
                out << indent << lhs << " = "
                    << (f.hasClamp ? ApplyClamp(key + ".as<i32>(" + lhs + ")", "i32", f) : key + ".as<i32>(" + lhs + ")")
                    << ";\n";
                break;
            case PropType::UInt:
                if (f.hasReject)
                {
                    out << indent << "if (const u32 v = " << key << ".as<u32>(" << lhs << "); "
                        << RejectRangeCondition("v", "u32", f) << ")\n";
                    out << indent << "    " << lhs << " = v;\n";
                    break;
                }
                out << indent << lhs << " = "
                    << (f.hasClamp ? ApplyClamp(key + ".as<u32>(" + lhs + ")", "u32", f) : key + ".as<u32>(" + lhs + ")")
                    << ";\n";
                break;
            case PropType::SmallUInt:
            case PropType::SmallInt:
            {
                // u8/u16/i8/i16: read via .as<decltype(member)> — yaml-cpp's char-type
                // decode special-case parses the numeric string and range-checks before
                // narrowing (an out-of-range / missing value keeps the default). Pairs
                // with the static_cast<u32>/<i32> emit. A Clamp annotation (issue #451)
                // casts its bounds to decltype(lhs) too, so the comparison stays within
                // the field's own (narrow) integer type.
                const std::string castT = "decltype(" + lhs + ")";
                const std::string readExpr = key + ".as<" + castT + ">(" + lhs + ")";
                if (f.hasReject)
                {
                    out << indent << "if (const " << castT << " v = " << readExpr << "; "
                        << RejectRangeCondition("v", castT, f) << ")\n";
                    out << indent << "    " << lhs << " = v;\n";
                    break;
                }
                out << indent << lhs << " = " << (f.hasClamp ? ApplyClamp(readExpr, castT, f) : readExpr) << ";\n";
                break;
            }
            case PropType::U64:
                out << indent << lhs << " = " << key << ".as<u64>(" << lhs << ");\n";
                break;
            case PropType::AssetHandle:
                // Read as u64, bridge back through the implicit UUID(u64) ctor; a
                // missing key keeps the constructor default (cast it to u64 for the
                // yaml-cpp fallback overload). Matches the hand-written blocks.
                out << indent << lhs << " = " << key << ".as<u64>(static_cast<u64>(" << lhs << "));\n";
                break;
            case PropType::Enum:
            {
                // Read as int, cast back to the member's own enum type via decltype —
                // robust to nested enums (e.g. Component::State) that aren't in scope by
                // their unqualified name at the SceneSerializer level. A missing key
                // keeps the default (cast it to int for the yaml-cpp fallback overload).
                // A Clamp annotation (issue #451) ranges the int value BEFORE the cast
                // back to the enum type — mirrors the hand-written
                // `static_cast<EnumType>(std::clamp(intValue, lo, hi))` idiom.
                const std::string readExpr = key + ".as<int>(static_cast<int>(" + lhs + "))";
                // A Reject annotation instead keeps the constructor default when the
                // value names no enumerator. That matters more than it looks: with
                // Clamp, a corrupt `7` on a 0..2 enum saturates to enumerator 2 — a
                // DIFFERENT VALID mode — whereas every other load path for such a
                // field maps anything unrecognised back to enumerator 0.
                if (f.hasReject)
                {
                    out << indent << "if (const int v = " << readExpr << "; "
                        << RejectRangeCondition("v", "int", f) << ")\n";
                    out << indent << "    " << lhs << " = static_cast<decltype(" << lhs << ")>(v);\n";
                    break;
                }
                out << indent << lhs << " = static_cast<decltype(" << lhs << ")>("
                    << (f.hasClamp ? ApplyClamp(readExpr, "int", f) : readExpr) << ");\n";
                break;
            }
            case PropType::String:
                out << indent << lhs << " = " << key << ".as<std::string>(" << lhs << ");\n";
                break;
            case PropType::FString:
                out << indent << lhs << " = " << key << ".as<std::string>(" << lhs << ".ToStdString());\n";
                break;
            default:
                break;
        }
    }
}

// SerializeEntity: `if (entity.HasComponent<T>()) { out << YAML::Key << "T"; … }`.
static void EmitSceneSerializeBlocks(std::ostream& out, const std::map<std::string, ComponentSerInfo>& comps)
{
    EmitSceneSerializerHeader(out, "serialize", "SerializeEntity", "`out` (YAML::Emitter&) and `entity` (Entity)");
    for (auto const& [name, info] : comps)
    {
        if (!info.trivial || kComponentsCustomSerialize.contains(name))
            continue;
        out << "if (entity.HasComponent<" << name << ">())\n";
        out << "{\n";
        out << "    out << YAML::Key << \"" << name << "\";\n";
        out << "    out << YAML::BeginMap; // " << name << "\n";
        out << "    auto const& comp = entity.GetComponent<" << name << ">();\n";
        EmitSerializeFields(out, info.fields, "comp", "    ", 0);
        out << "    out << YAML::EndMap; // " << name << "\n";
        out << "}\n\n";
    }
}

// DeserializeEntityComponents: `if (auto node = entity["T"]; node) { … }`.
static void EmitSceneDeserializeBlocks(std::ostream& out, const std::map<std::string, ComponentSerInfo>& comps)
{
    EmitSceneSerializerHeader(out, "deserialize", "DeserializeEntityComponents",
                              "`entity` (const YAML::Node&) and `deserializedEntity` (Entity&)");
    for (auto const& [name, info] : comps)
    {
        if (!info.trivial || kComponentsCustomSerialize.contains(name))
            continue;
        out << "if (auto node = entity[\"" << name << "\"]; node)\n";
        out << "{\n";
        out << "    auto& comp = deserializedEntity.AddComponent<" << name << ">();\n";
        EmitDeserializeFields(out, info.fields, "comp", "node", "    ", 0);
        out << "}\n\n";
    }
}

// ════════════════════════════════════════════════════════════════════════════
// Binary scene-sidecar codegen (issue #525). Parallels the YAML emitters above
// but drives the .scenebin fast path: typed binary read/write for exactly the
// same auto-serializable component set. The classification (SerField trees) is
// reused verbatim — only the emit differs. Leaf values bottom out in the
// SceneBinIO::Write/Read overloads (Scene/SceneBinaryIO.h); container / nested-
// struct / Ref framing is emitted inline here, mirroring EmitSerializeFields.
// ════════════════════════════════════════════════════════════════════════════

// FNV-1a 32-bit of the component type name — the stable on-disk ComponentId used
// to tag each binary component block. Compiler-independent (unlike entt's
// type_hash), so sidecars are portable. MUST stay bit-identical to the constexpr
// SceneBinIO::ComponentId in Scene/SceneBinaryIO.h (same seed / prime).
static std::uint32_t SceneBinComponentId(const std::string& name)
{
    std::uint32_t hash = 2166136261u;
    for (char c : name)
    {
        hash ^= static_cast<unsigned char>(c);
        hash *= 16777619u;
    }
    return hash;
}

// A depth-suffixed local name, e.g. "bn0" / "btmp1", so nested container loops
// don't shadow each other (-Wshadow).
static std::string BinVar(const char* base, int depth)
{
    return std::string(base) + std::to_string(depth);
}

// Emit the post-read range clamp for a scalar / vec3 field carrying
// OLO_SERIALIZE(Clamp, …). Applied after the value has been read into `lhs`;
// reuses the same ApplyClamp / ApplyVectorClamp assemblers as the YAML path.
static void EmitBinaryClamp(std::ostream& out, const std::string& indent, const std::string& lhs, const SerField& f)
{
    switch (f.type)
    {
        case PropType::Float:
            out << indent << lhs << " = " << ApplyClamp(lhs, "f32", f) << ";\n";
            break;
        case PropType::Int:
            out << indent << lhs << " = " << ApplyClamp(lhs, "i32", f) << ";\n";
            break;
        case PropType::UInt:
            out << indent << lhs << " = " << ApplyClamp(lhs, "u32", f) << ";\n";
            break;
        case PropType::SmallUInt:
        case PropType::SmallInt:
            out << indent << lhs << " = " << ApplyClamp(lhs, "decltype(" + lhs + ")", f) << ";\n";
            break;
        case PropType::Enum:
            out << indent << lhs << " = static_cast<decltype(" << lhs << ")>("
                << ApplyClamp("static_cast<int>(" + lhs + ")", "int", f) << ");\n";
            break;
        case PropType::Vec3:
        case PropType::Vec4:
            out << indent << lhs << " = " << ApplyVectorClamp(lhs, f) << ";\n";
            break;
        default:
            break; // ParseComponentFields never sets hasClamp on other types
    }
}

// Binary-path counterpart of the YAML Reject emit. The clamp form above can read
// straight into `lhs` and fix it up afterwards, but "keep the constructor
// default" cannot — by then the read has already overwritten it. So read into a
// scoped temp (the stream still advances either way, which is what keeps the
// rest of the record aligned) and assign only when the value is in range.
//
// A non-finite float fails every comparison and is therefore rejected too, which
// matches the YAML path's TryReadFiniteF32 guard.
static void EmitBinaryReject(std::ostream& out, const std::string& indent, const std::string& lhs, const SerField& f)
{
    const bool isEnum = f.type == PropType::Enum;
    const std::string fieldType = "decltype(" + lhs + ")";
    const std::string wireType = isEnum ? "i32" : fieldType;
    const std::string assignedValue = isEnum ? "static_cast<" + fieldType + ">(v)" : "v";
    out << indent << "{\n";
    out << indent << "    " << wireType << " v{};\n";
    out << indent << "    if (!SceneBinIO::Read(reader, v)) return false;\n";
    out << indent << "    if (" << RejectRangeCondition("v", wireType, f) << ")\n";
    out << indent << "        " << lhs << " = " << assignedValue << ";\n";
    out << indent << "}\n";
}

// Recursively emit the binary WRITES for `fields` of a struct instance reached
// via `inst`. Mirrors EmitSerializeFields: nested structs write their members
// inline (no keys — fixed field order), a std::vector/std::unordered_set writes a
// u32 count then each element, a std::unordered_map<std::string,V> writes a u32
// count then sorted (key,value) pairs, a Ref<T> writes its asset handle as a u64.
static void EmitBinaryWriteFields(std::ostream& out, const std::vector<SerField>& fields,
                                  const std::string& inst, const std::string& indent, int depth)
{
    for (auto const& f : fields)
    {
        const char* sizeMethod = f.isTArray ? "Num" : "size";
        const std::string access = inst + "." + f.member;
        if (f.type == PropType::Struct)
        {
            if (f.isVector)
            {
                const std::string ev = BinVar("be", depth);
                out << indent << "SceneBinIO::WriteU32(out, static_cast<u32>(" << access << "." << sizeMethod << "()));\n";
                out << indent << "for (auto const& " << ev << " : " << access << ")\n";
                out << indent << "{\n";
                EmitBinaryWriteFields(out, f.subFields, ev, indent + "    ", depth + 1);
                out << indent << "}\n";
            }
            else
            {
                EmitBinaryWriteFields(out, f.subFields, access, indent, depth);
            }
            continue;
        }
        if (f.type == PropType::Ref)
        {
            out << indent << "SceneBinIO::WriteU64(out, (" << access << " && " << access
                << "->GetHandle() != 0) ? static_cast<u64>(" << access << "->GetHandle()) : 0ull);\n";
            continue;
        }
        if (f.isSet)
        {
            const std::string sorted = BinVar("bset", depth);
            const std::string ev = BinVar("be", depth);
            out << indent << "{\n";
            out << indent << "    std::vector<decltype(" << access << ")::value_type> " << sorted << "("
                << access << ".begin(), " << access << ".end());\n";
            if (f.type == PropType::AssetHandle)
                out << indent << "    std::ranges::sort(" << sorted
                    << ", [](auto const& lhs, auto const& rhs) { return static_cast<u64>(lhs) < static_cast<u64>(rhs); });\n";
            else
                out << indent << "    std::ranges::sort(" << sorted << ");\n";
            out << indent << "    SceneBinIO::WriteU32(out, static_cast<u32>(" << sorted << ".size()));\n";
            out << indent << "    for (auto const& " << ev << " : " << sorted << ")\n";
            out << indent << "        SceneBinIO::Write(out, " << ev << ");\n";
            out << indent << "}\n";
            continue;
        }
        if (f.isMap)
        {
            const std::string keys = BinVar("bkeys", depth);
            const std::string entry = BinVar("bentry", depth);
            const std::string k = BinVar("bk", depth);
            out << indent << "{\n";
            out << indent << "    std::vector<std::string> " << keys << ";\n";
            out << indent << "    " << keys << ".reserve(" << access << "." << sizeMethod << "());\n";
            out << indent << "    for (auto const& " << entry << " : " << access << ")\n";
            out << indent << "        " << keys << ".push_back(" << entry << ".first);\n";
            out << indent << "    std::ranges::sort(" << keys << ");\n";
            out << indent << "    SceneBinIO::WriteU32(out, static_cast<u32>(" << keys << ".size()));\n";
            out << indent << "    for (auto const& " << k << " : " << keys << ")\n";
            out << indent << "    {\n";
            out << indent << "        SceneBinIO::Write(out, " << k << ");\n";
            out << indent << "        SceneBinIO::Write(out, " << access << ".at(" << k << "));\n";
            out << indent << "    }\n";
            out << indent << "}\n";
            continue;
        }
        if (f.isVector)
        {
            const std::string ev = BinVar("be", depth);
            out << indent << "SceneBinIO::WriteU32(out, static_cast<u32>(" << access << "." << sizeMethod << "()));\n";
            out << indent << "for (auto const& " << ev << " : " << access << ")\n";
            out << indent << "    SceneBinIO::Write(out, " << ev << ");\n";
            continue;
        }
        // Scalar / string / glm / enum / AssetHandle leaf — the SceneBinIO::Write
        // overload set picks the encoding from the member's actual C++ type.
        out << indent << "SceneBinIO::Write(out, " << access << ");\n";
    }
}

// Recursively emit the binary READS for `fields` into a struct instance reached
// via `inst`, from the SceneBinIO::Reader `reader`. Any short read / bad value
// makes the enclosing Read function `return false` (the caller rolls the whole
// scene back and falls to YAML). Mirrors EmitBinaryWriteFields exactly.
static void EmitBinaryReadFields(std::ostream& out, const std::vector<SerField>& fields,
                                 const std::string& inst, const std::string& indent, int depth)
{
    for (auto const& f : fields)
    {
        const char* elementType = f.isTArray ? "ElementType" : "value_type";
        const char* clearMethod = f.isTArray ? "Empty" : "clear";
        const char* reserveMethod = f.isTArray ? "Reserve" : "reserve";
        const char* appendMethod = f.isTArray ? "Add" : "push_back";
        const std::string lhs = inst + "." + f.member;
        if (f.type == PropType::Struct)
        {
            if (f.isVector)
            {
                const std::string n = BinVar("bn", depth);
                const std::string tmp = BinVar("btmp", depth);
                out << indent << "{\n";
                out << indent << "    u32 " << n << " = 0;\n";
                out << indent << "    if (!SceneBinIO::ReadU32(reader, " << n << ") || " << n
                    << " > SceneBinIO::MaxContainerElements) return false;\n";
                out << indent << "    " << lhs << "." << clearMethod << "();\n";
                out << indent << "    " << lhs << "." << reserveMethod << "(" << n << ");\n";
                out << indent << "    for (u32 bi" << depth << " = 0; bi" << depth << " < " << n << "; ++bi" << depth << ")\n";
                out << indent << "    {\n";
                out << indent << "        decltype(" << lhs << ")::" << elementType << " " << tmp << "{};\n";
                EmitBinaryReadFields(out, f.subFields, tmp, indent + "        ", depth + 1);
                out << indent << "        " << lhs << "." << appendMethod << "(std::move(" << tmp << "));\n";
                out << indent << "    }\n";
                out << indent << "}\n";
            }
            else
            {
                EmitBinaryReadFields(out, f.subFields, lhs, indent, depth);
            }
            continue;
        }
        if (f.type == PropType::Ref)
        {
            const std::string h = BinVar("bh", depth);
            out << indent << "{\n";
            out << indent << "    u64 " << h << " = 0;\n";
            out << indent << "    if (!SceneBinIO::ReadU64(reader, " << h << ")) return false;\n";
            out << indent << "    if (!RestoreSceneAssetReference(" << lhs << ", " << h;
            if (f.textureSRGB)
                out << (*f.textureSRGB ? ", true" : ", false");
            out << ")) return false;\n";
            out << indent << "}\n";
            continue;
        }
        if (f.isSet)
        {
            const std::string n = BinVar("bn", depth);
            const std::string v = BinVar("bv", depth);
            out << indent << "{\n";
            out << indent << "    u32 " << n << " = 0;\n";
            out << indent << "    if (!SceneBinIO::ReadU32(reader, " << n << ") || " << n
                << " > SceneBinIO::MaxContainerElements) return false;\n";
            out << indent << "    " << lhs << "." << clearMethod << "();\n";
            out << indent << "    for (u32 bi" << depth << " = 0; bi" << depth << " < " << n << "; ++bi" << depth << ")\n";
            out << indent << "    {\n";
            out << indent << "        decltype(" << lhs << ")::" << elementType << " " << v << "{};\n";
            out << indent << "        if (!SceneBinIO::Read(reader, " << v << ")) return false;\n";
            out << indent << "        " << lhs << ".insert(std::move(" << v << "));\n";
            out << indent << "    }\n";
            out << indent << "}\n";
            continue;
        }
        if (f.isMap)
        {
            const std::string n = BinVar("bn", depth);
            const std::string k = BinVar("bk", depth);
            const std::string v = BinVar("bv", depth);
            out << indent << "{\n";
            out << indent << "    u32 " << n << " = 0;\n";
            out << indent << "    if (!SceneBinIO::ReadU32(reader, " << n << ") || " << n
                << " > SceneBinIO::MaxContainerElements) return false;\n";
            out << indent << "    " << lhs << "." << clearMethod << "();\n";
            out << indent << "    for (u32 bi" << depth << " = 0; bi" << depth << " < " << n << "; ++bi" << depth << ")\n";
            out << indent << "    {\n";
            out << indent << "        std::string " << k << ";\n";
            out << indent << "        if (!SceneBinIO::Read(reader, " << k << ")) return false;\n";
            out << indent << "        decltype(" << lhs << ")::mapped_type " << v << "{};\n";
            out << indent << "        if (!SceneBinIO::Read(reader, " << v << ")) return false;\n";
            out << indent << "        " << lhs << "[std::move(" << k << ")] = std::move(" << v << ");\n";
            out << indent << "    }\n";
            out << indent << "}\n";
            continue;
        }
        if (f.isVector)
        {
            const std::string n = BinVar("bn", depth);
            const std::string v = BinVar("bv", depth);
            out << indent << "{\n";
            out << indent << "    u32 " << n << " = 0;\n";
            out << indent << "    if (!SceneBinIO::ReadU32(reader, " << n << ") || " << n
                << " > SceneBinIO::MaxContainerElements) return false;\n";
            out << indent << "    " << lhs << "." << clearMethod << "();\n";
            out << indent << "    " << lhs << "." << reserveMethod << "(" << n << ");\n";
            out << indent << "    for (u32 bi" << depth << " = 0; bi" << depth << " < " << n << "; ++bi" << depth << ")\n";
            out << indent << "    {\n";
            out << indent << "        decltype(" << lhs << ")::" << elementType << " " << v << "{};\n";
            out << indent << "        if (!SceneBinIO::Read(reader, " << v << ")) return false;\n";
            out << indent << "        " << lhs << "." << appendMethod << "(std::move(" << v << "));\n";
            out << indent << "    }\n";
            out << indent << "}\n";
            continue;
        }
        // Scalar / string / glm / enum / AssetHandle leaf.
        if (f.hasReject)
        {
            EmitBinaryReject(out, indent, lhs, f);
            continue;
        }
        out << indent << "if (!SceneBinIO::Read(reader, " << lhs << ")) return false;\n";
        if (f.hasClamp)
            EmitBinaryClamp(out, indent, lhs, f);
    }
}

static void EmitSceneBinaryHeader(std::ostream& out, const char* verb, const char* locals)
{
    out << "// Auto-generated by OloHeaderTool — DO NOT EDIT MANUALLY\n";
    out << "// Re-generate with: cmake --build build --target GenerateBindings\n";
    out << "//\n";
    out << "// Per-component .scenebin binary " << verb << " blocks (issue #525) for the same\n";
    out << "// auto-serializable component set as the YAML SceneSerializer codegen. Leaf\n";
    out << "// values go through the SceneBinIO::Write/Read overloads; each block is tagged\n";
    out << "// with a stable FNV-1a-32 ComponentId of the type name.\n";
    out << "//\n";
    out << "// #include'd where " << locals << " are in scope.\n\n";
}

// SceneBinaryWriteComponents.Generated.inl — `if (entity.HasComponent<T>()) {
// WriteU32(id); <writes>; }` blocks, appended after the hand-written Transform block.
static void EmitSceneBinaryWriteBlocks(std::ostream& out, const std::map<std::string, ComponentSerInfo>& comps)
{
    EmitSceneBinaryHeader(out, "write", "`out` (std::ostream&) and `entity` (Entity)");
    for (auto const& [name, info] : comps)
    {
        if (!info.trivial || kComponentsCustomSerialize.contains(name))
            continue;
        out << "if (entity.HasComponent<" << name << ">())\n";
        out << "{\n";
        out << "    SceneBinIO::WriteU32(out, " << SceneBinComponentId(name) << "u); // " << name << "\n";
        out << "    auto const& comp = entity.GetComponent<" << name << ">();\n";
        EmitBinaryWriteFields(out, info.fields, "comp", "    ", 0);
        out << "}\n\n";
    }
}

// SceneBinaryReadComponents.Generated.inl — `case id: { comp = AddComponent<T>();
// <reads>; break; }` cases, spliced into the component-id switch.
static void EmitSceneBinaryReadBlocks(std::ostream& out, const std::map<std::string, ComponentSerInfo>& comps)
{
    EmitSceneBinaryHeader(out, "read", "`reader` (SceneBinIO::Reader&) and `deserializedEntity` (Entity&)");
    for (auto const& [name, info] : comps)
    {
        if (!info.trivial || kComponentsCustomSerialize.contains(name))
            continue;
        out << "case " << SceneBinComponentId(name) << "u: // " << name << "\n";
        out << "{\n";
        out << "    auto& comp = deserializedEntity.AddComponent<" << name << ">();\n";
        EmitBinaryReadFields(out, info.fields, "comp", "    ", 0);
        out << "    break;\n";
        out << "}\n";
    }
}

// SceneBinaryCoveredComponents.Generated.inl — inserts each covered component's
// entt::type_hash into the runtime `ids` set used by the per-entity
// representability check (is every component of this entity binary-covered?).
static void EmitSceneBinaryCoveredIds(std::ostream& out, const std::map<std::string, ComponentSerInfo>& comps)
{
    out << "// Auto-generated by OloHeaderTool — DO NOT EDIT MANUALLY\n";
    out << "// Re-generate with: cmake --build build --target GenerateBindings\n";
    out << "//\n";
    out << "// Runtime entt::type_hash of every binary-covered component (issue #525),\n";
    out << "// inserted into the `ids` set. #include'd where `ids`\n";
    out << "// (std::unordered_set<entt::id_type>&) is in scope.\n\n";
    for (auto const& [name, info] : comps)
    {
        if (!info.trivial || kComponentsCustomSerialize.contains(name))
            continue;
        out << "ids.insert(entt::type_hash<" << name << ">::value());\n";
    }
}

// ════════════════════════════════════════════════════════════════════════════
// MCP generic-field-write registry codegen (issue #607)
//
// The editor's MCP diagnostics server exposes `olo_entity_set_field`, an
// undoable, UUID-keyed write over a (component, field) -> typed-setter registry
// (OloEditor/src/MCP/McpGenericFieldWrite.h). That registry used to be a
// hand-written list of 9 components — exactly the sort of hand-maintained
// touch-point that silently rots as components are added. It is now generated
// from the SAME full data-member scan (ClassifyComponents) that drives the
// scene serializer, so every component whose fields are practically editable is
// reachable from MCP the moment it compiles.
//
// The parser already does the hard, fail-safe part for us:
//   * a NON-PUBLIC member is never collected (it only marks the component
//     non-trivial), so the generated `&Comp::Member` always compiles;
//   * an OLO_SERIALIZE(Skip) member (runtime-only state) is dropped entirely;
//   * an unrecognised / non-trivial member type is skipped.
// Crucially, `ComponentSerInfo::fields` is populated even for a NON-trivial
// component — `trivial` only says "every member was recognised". So a component
// the scene serializer keeps hand-written (Rigidbody3DComponent, MeshComponent,
// …) still contributes its recognised public fields here, which is exactly what
// a debugging agent reaches for.
// ════════════════════════════════════════════════════════════════════════════

// Components deliberately NOT exposed to `olo_entity_set_field`: per-tick
// runtime-derived state that is recomputed every frame (writing it from MCP is
// meaningless at best, corrupting at worst) and entity identity (the UUID is the
// addressing key — rewriting it would break the very handle used to address the
// entity). This mirrors kComponentsNotInTuple minus TagComponent, which IS a
// legitimate editable label. Guarded by McpFieldRegistryTest.
static const std::set<std::string> kComponentsNotFieldEditable = {
    "IDComponent",
    "WorldTransformComponent",
    "UIResolvedRectComponent",
    "DialogueStateComponent",
    "SpringBoneStateComponent",
    "NoiseAnimationStateComponent",
    "RetargetingStateComponent",
    "FootIKStateComponent",
    "LocomotionStateComponent",
    "ProjectileComponent",
    "ImpactDecalComponent",
    // RelationshipComponent is the scene GRAPH, not per-entity data. Its
    // m_ParentHandle and the parent's m_Children are two halves of one link, and
    // only Entity::SetParent updates both; writing the handle alone leaves them
    // disagreeing, which Scene::PropagateWorldTransforms calls out by name as
    // "data corruption, not a supported path" (it stops descending rather than
    // trusting the link). A raw field write would therefore report success and
    // reparent nothing - and could install a cycle that never met SetParent's
    // guard. Reparenting needs a node that calls SetParent, not a field write.
    "RelationshipComponent",
};

// Individual fields kept out of the LIVE-WRITE registries (MCP's
// `olo_entity_set_field` and the visual-script field setter), keyed
// "Component.Field" exactly like kHandWrittenFieldClamps.
//
// This exists because component-level exclusion is too blunt for a component that
// mixes authored settings with per-tick derived state. AnimationStateComponent was
// excluded wholesale on the grounds that "every field is playback state the
// animation system rewrites each tick" — true of the clock and the blend, but NOT
// of m_IsPlaying, which the animation system only ever READS: it is the gate Scene
// tests before updating at all, and m_BlendDuration, which is authored in the scene
// file and only read. Excluding them meant there was no way to start or stop a clip
// from outside the editor at all, so a live check of anything animation-driven
// could not be set up.
//
// The rule for adding here: a system WRITES the field every tick (so a live write
// is overwritten before anyone sees it), or writing it alone leaves the component
// internally inconsistent.
static const std::set<std::string> kFieldsNotLiveEditable = {
    // Playback clocks and blend state: rewritten by AnimationSystem::Update every
    // tick from the clips themselves.
    "AnimationStateComponent.State",
    "AnimationStateComponent.CurrentTime",
    "AnimationStateComponent.NextTime",
    "AnimationStateComponent.BlendFactor",
    "AnimationStateComponent.BlendTime",
    "AnimationStateComponent.Blending",
    // The blend target's loop flag (issue #1533): set by ApplyClipRequest with
    // the target and moved into m_Loop when the blend completes. Written alone
    // it describes a blend that was never started; RequestedLoop is the input.
    "AnimationStateComponent.NextLoop",
    // Selects a clip out of m_AvailableClips, but m_CurrentClip is what the sampler
    // actually reads. Writing the index alone changes nothing and leaves the two
    // disagreeing — clip selection needs a node that sets both.
    "AnimationStateComponent.CurrentClipIndex",
    // Consumed once at load to rebuild the animated model; writing it live reloads
    // nothing.
    "AnimationStateComponent.SourceFilePath",
    // This tick's extracted root motion: AnimationSystem::Update writes both every
    // tick and the scheduler's RootMotionApply consumes and clears them in the same
    // tick. A live write is gone before any system could act on it.
    "AnimationStateComponent.RootMotionTranslation",
    "AnimationStateComponent.RootMotionRotation",
    "AnimationStateComponent.HasRootMotion",
};

// Ranges the SceneSerializer's HAND-WRITTEN deserialize enforces but which are
// not expressible as an OLO_SERIALIZE(Clamp) annotation yet (the component is in
// kComponentsCustomSerialize, so its annotations would be ignored by the
// serializer codegen — the range lives in the hand-written block instead). An MCP
// write that bypassed these would put the component into a state a scene load
// could never produce, so they are re-declared here, keyed "Component.Field".
//
// ONLY inclusive numeric bounds that are literally present in the hand-written
// deserialize are listed — each entry is traceable to a line in
// SceneSerializer.cpp::DeserializeEntityComponents. Strict `> 0` guards (e.g.
// LightProbeVolumeComponent::Spacing, ReflectionProbeComponent::InfluenceRadius)
// are deliberately NOT approximated with an invented epsilon; they stay
// unclamped here and are called out in docs/guides/mcp-diagnostics-server.md.
// The real fix — and the follow-up this leaves behind — is to migrate those
// hand-written clamps onto OLO_SERIALIZE(Clamp, Min=…, Max=…), after which MCP
// inherits them for free with no entry in this table.
struct FieldRange
{
    std::optional<std::string> min;
    std::optional<std::string> max;
};
static const std::map<std::string, FieldRange> kHandWrittenFieldClamps = {
    // SphereAreaLightComponent — deserialize REJECTS a negative value (keeps the
    // default); MCP clamps to the same floor rather than silently accepting it.
    { "SphereAreaLightComponent.Intensity", { std::string("0.0f"), std::nullopt } },
    { "SphereAreaLightComponent.Radius", { std::string("0.0f"), std::nullopt } },
    { "SphereAreaLightComponent.Range", { std::string("0.0f"), std::nullopt } },
    // ReflectionProbeComponent — `std::clamp(m_Resolution, 16u, 2048u)` + `< 0.0f`
    // rejects on Intensity / BlendDistance.
    { "ReflectionProbeComponent.Resolution", { std::string("16u"), std::string("2048u") } },
    { "ReflectionProbeComponent.Intensity", { std::string("0.0f"), std::nullopt } },
    { "ReflectionProbeComponent.BlendDistance", { std::string("0.0f"), std::nullopt } },
    // LightProbeVolumeComponent — `< 0.0f` reject on Intensity.
    { "LightProbeVolumeComponent.Intensity", { std::string("0.0f"), std::nullopt } },
    // StreamingVolumeComponent — `std::max(LoadRadius, 1.0f)`.
    { "StreamingVolumeComponent.LoadRadius", { std::string("1.0f"), std::nullopt } },
    // TerrainComponent — the radial island mask (issue #880). Both are sanitized
    // on scene load and in the save-game reader; mirroring the ranges here keeps
    // an MCP write behaving exactly like a reload of the same value.
    { "TerrainComponent.HeightShaping.IslandFalloff", { std::string("0.0f"), std::string("1.0f") } },
    { "TerrainComponent.HeightShaping.IslandFalloffRadius", { std::string("0.0f"), std::string("0.5f") } },
};

// The field types the MCP write tool can coerce from JSON and echo back
// (McpGenericFieldWrite.h's CoerceJson / FieldToJson / FieldChanged). Everything
// else — a plain u64, an integer-vector / quaternion / matrix, a nested struct, a
// Ref<T>, and every container (vector / set / map) — has no scalar JSON shape in
// the tool's contract and is skipped. Skipping is safe and silent: the field is
// simply not writable, and `olo_entity_list_fields` shows exactly what is.
static bool IsMcpEditableField(const SerField& f)
{
    if (f.isVector || f.isSet || f.isMap)
        return false;
    switch (f.type)
    {
        case PropType::Bool:
        case PropType::Int:
        case PropType::UInt:
        case PropType::SmallInt:
        case PropType::SmallUInt:
        case PropType::Float:
        case PropType::Vec2:
        case PropType::Vec3:
        case PropType::Vec4:
        case PropType::String:
        case PropType::AssetHandle:
        case PropType::Enum:
            return true;
        default:
            return false;
    }
}

// Whether a range (clamp) can be applied to this field type by the MCP tool —
// the numeric types plus the float vectors (clamped component-wise), mirroring
// the serializer's own kClampEligible set (scalars + glm::vec3) but widened to
// vec2/vec4 since the same component-wise clamp is well-defined there.
static bool IsRangeableField(const SerField& f)
{
    switch (f.type)
    {
        case PropType::Int:
        case PropType::UInt:
        case PropType::SmallInt:
        case PropType::SmallUInt:
        case PropType::Float:
        case PropType::Enum:
        case PropType::Vec2:
        case PropType::Vec3:
        case PropType::Vec4:
            return true;
        default:
            return false;
    }
}

static std::string McpBound(const std::optional<std::string>& expr)
{
    return expr ? ("OLO_GFW_BOUND(" + *expr + ")") : std::string("OLO_GFW_NO_BOUND");
}

// How deep the MCP emitter follows a nested-record chain. `System.Emitter.Shape.X`
// is depth 3; nothing real needs more, and the cap keeps a pathological type graph
// (or a leaf-name collision in the record registry) from exploding the registry.
constexpr int kFieldMaxNestingDepth = 4;

// Recursively emit the registry entries for one component's field list. A
// PropType::Struct member — trivial (LODGroupComponent's LODGroup) or PARTIAL
// (ParticleSystemComponent's ParticleSystem) — is DESCENDED into rather than
// skipped: its public, JSON-coercible leaves become dotted fields addressed by a
// member-access chain (`System.Emitter.RateOverTime`), which the OLO_GFW_FIELD macro
// turns into an accessor lambda. Containers (vector / set / map) are not descended:
// a dotted path cannot address an element, and there is no static field name for one.
static void EmitMcpFieldsRecursive(std::ostream& out, const std::string& component,
                                   const std::vector<SerField>& fields,
                                   const std::string& keyPrefix, const std::string& memberPrefix,
                                   int depth, std::size_t& emitted);

// Registry entries stop accumulating in the current chunk function once it holds
// this many; the next component block opens a new one. ~1600 entries / 48 ≈ 34
// chunk functions of a size clang-cl+ASan digests comfortably.
static constexpr std::size_t kMcpChunkMaxEntries = 48;

// Emits the registry as CHUNKED static functions plus a BuildRegistryChunks
// driver, instead of one flat function body. The flat form — ~1600 closure-heavy
// push_backs in a single BuildRegistry() — ran clang-cl Release+ASan out of
// memory on CI ("paging file too small"): compiler peak memory scales with the
// largest FUNCTION, not the TU, so splitting the TU alone was not enough. Blocks
// are added per component, so a chunk can exceed kMcpChunkMaxEntries by at most
// one component's field count.
class ChunkWriter
{
  public:
    // `entryType` is the element type of the vector each chunk fills - the MCP
    // registry's FieldEntry, or the visual-script registry's own entry type. The
    // two registries are emitted into different files consumed by different TUs,
    // so the chunk/driver function names are shared but never collide.
    ChunkWriter(std::ostream& out, std::string entryType)
        : m_Out(out), m_EntryType(std::move(entryType))
    {
    }

    void AddBlock(const std::string& blockText, std::size_t entryCount)
    {
        if (!m_Open || m_ChunkEntries >= kMcpChunkMaxEntries)
        {
            CloseChunk();
            m_Out << "static void BuildRegistryChunk" << m_ChunkCount
                  << "(std::vector<" << m_EntryType << ">& registry)\n{\n";
            ++m_ChunkCount;
            m_ChunkEntries = 0;
            m_Open = true;
        }
        m_Out << blockText;
        m_ChunkEntries += entryCount;
    }

    // Close the last chunk and emit the driver the including TU calls.
    void Finish()
    {
        CloseChunk();
        m_Out << "static void BuildRegistryChunks(std::vector<" << m_EntryType << ">& registry)\n{\n";
        for (std::size_t i = 0; i < m_ChunkCount; ++i)
            m_Out << "    BuildRegistryChunk" << i << "(registry);\n";
        m_Out << "}\n";
    }

  private:
    void CloseChunk()
    {
        if (m_Open)
            m_Out << "}\n\n";
        m_Open = false;
    }

    std::ostream& m_Out;
    std::string m_EntryType;
    std::size_t m_ChunkEntries = 0;
    std::size_t m_ChunkCount = 0;
    bool m_Open = false;
};

// Emit the registry body #include'd (at anonymous-namespace scope) by
// McpFieldRegistry.cpp. Returns the number of (component, field) pairs emitted.
static std::size_t EmitMcpFieldRegistry(ChunkWriter& writer, std::ostream& header,
                                        const std::map<std::string, ComponentSerInfo>& comps)
{
    header << "// Auto-generated by OloHeaderTool — DO NOT EDIT MANUALLY\n";
    header << "// Re-generate with: cmake --build build --target GenerateBindings\n";
    header << "//\n";
    header << "// The MCP `olo_entity_set_field` / `olo_entity_list_fields` field registry\n";
    header << "// (issue #607). One entry per public, JSON-coercible data member of every\n";
    header << "// `struct *Component` under OloEngine/src, minus the runtime-only components\n";
    header << "// in the generator's kComponentsNotFieldEditable set and minus every field the\n";
    header << "// shared field scan drops (non-public, OLO_SERIALIZE(Skip), or a type with no\n";
    header << "// scalar JSON shape: u64 / ivec / quat / mat / struct / Ref<T> / container).\n";
    header << "//\n";
    header << "// A ranged entry (OLO_GFW_FIELD_RANGE) carries the SAME bounds the scene\n";
    header << "// serializer enforces on load — from the field's OLO_SERIALIZE(Clamp, …)\n";
    header << "// annotation, or (for a component the serializer keeps hand-written) from the\n";
    header << "// generator's kHandWrittenFieldClamps table. A write outside the range is CLAMPED and\n";
    header << "// reported as `clamped: true` with the original `requestedValue`.\n";
    header << "//\n";
    header << "// #include'd at anonymous-namespace scope in McpFieldRegistry.cpp, where\n";
    header << "// FieldEntry and the OLO_GFW_* macros are in scope. The entries are split\n";
    header << "// across BuildRegistryChunkN functions (driver: BuildRegistryChunks) so no\n";
    header << "// single function is large enough to run clang-cl Release+ASan out of\n";
    header << "// memory — see ChunkWriter in tools/OloHeaderTool/main.cpp.\n\n";

    std::size_t emitted = 0;
    for (auto const& [name, info] : comps)
    {
        if (kComponentsNotFieldEditable.contains(name))
            continue;

        std::ostringstream body;
        std::size_t before = emitted;
        EmitMcpFieldsRecursive(body, name, info.fields, "", "", 0, emitted);
        if (emitted == before)
            continue; // no writable leaf anywhere in this component

        writer.AddBlock("// " + name + "\n" + body.str() + "\n", emitted - before);
    }
    return emitted;
}

static void EmitMcpFieldsRecursive(std::ostream& out, const std::string& component,
                                   const std::vector<SerField>& fields,
                                   const std::string& keyPrefix, const std::string& memberPrefix,
                                   int depth, std::size_t& emitted)
{
    for (const SerField& f : fields)
    {
        if (f.isVector || f.isSet || f.isMap)
            continue; // no static field name for a container element

        if (f.type == PropType::Struct)
        {
            if (depth + 1 >= kFieldMaxNestingDepth)
                continue;
            EmitMcpFieldsRecursive(out, component, f.subFields, keyPrefix + f.key + ".",
                                   memberPrefix + f.member + ".", depth + 1, emitted);
            continue;
        }
        if (!IsMcpEditableField(f))
            continue;

        const std::string key = keyPrefix + f.key;
        if (kFieldsNotLiveEditable.contains(component + "." + key))
            continue;

        FieldRange range;
        // Reject shares Clamp's bounds here. MCP only knows how to RANGE a write,
        // not to refuse one, so a Reject field is clamped at the MCP boundary
        // rather than left unvalidated — bounded-to-a-valid-enumerator beats
        // "anything goes", and it keeps a live editor write from setting a value
        // the scene loader would then silently discard on reload.
        if ((f.hasClamp || f.hasReject) && IsRangeableField(f))
            range = FieldRange{ f.clampMin, f.clampMax };
        // kHandWrittenFieldClamps is keyed by the FULL dotted field name, so a hand-written
        // serializer's clamp on a nested field would be spelled "Comp.Sub.Field".
        if (auto it = kHandWrittenFieldClamps.find(component + "." + key);
            it != kHandWrittenFieldClamps.end() && IsRangeableField(f))
            range = it->second;

        if (range.min || range.max)
        {
            out << "registry.push_back(OLO_GFW_FIELD_RANGE(" << component << ", \"" << key << "\", "
                << memberPrefix << f.member << ", " << McpBound(range.min) << ", " << McpBound(range.max) << "));\n";
        }
        else
        {
            out << "registry.push_back(OLO_GFW_FIELD(" << component << ", \"" << key << "\", "
                << memberPrefix << f.member << "));\n";
        }
        ++emitted;
    }
}

// ─── MCP setter-based field registry (OLO_PROPERTY reuse) ───────────────────────
//
// AudioSourceComponent slice (issue #607). Some components keep their authored
// data behind a PRIVATE member reached only through OLO_PROPERTY's custom Get/Set
// expressions — AudioSourceComponent's 16 parameters all live behind `private
// std::unique_ptr<AudioSourceColdData> m_Cold` (see Components.h). Those fields are
// invisible to CollectComponentFields/ParseComponentFields (a non-public member
// only marks the component non-trivial and is dropped) and unsound to write through
// EmitMcpFieldsRecursive's MakeFieldAccess path, which copies the whole component,
// mutates the copy, and swaps it in via ComponentChangeCommand<C>:
// AudioSourceComponent::operator= resets ActiveEventID to 0 and never re-invokes
// Source->SetVolume()/SetPitch()/etc, so that path would silently detach a playing
// sound on every write. This emitter reuses the ALREADY-COLLECTED OLO_PROPERTY scan
// (the same `components` ParseHeaders produces for EmitCppBindings/scripting) to
// generate MakeSetterField<C, F> registrations instead, which apply the Get/Set
// expression pair DIRECTLY on the live component (see McpGenericFieldWrite.h's
// MakeSetterField doc comment).
//
// Deliberately an ALLOWLIST, not "every OLO_PROPERTY component": most components
// with an OLO_PROPERTY custom accessor ALSO have the field reachable as a plain
// public (nested-)struct member, already covered by EmitMcpFieldRegistry's
// MakeFieldAccess path — routing those through MakeSetterField too would just
// double-register the same (Component, Field) pair (Find() would still resolve
// correctly, since it returns the first match, but the second entry is dead weight
// and a future edit could make the two silently disagree). Extend this set only for
// a component whose OLO_PROPERTY fields are hidden behind a private member the same
// way AudioSourceComponent's are — MorphTargetComponent's map-keyed Weights is the
// next known candidate (issue #607 follow-up) once map-key addressing exists; adding
// it here today would just generate field names for keys that don't exist until a
// MorphTargetSet is bound at runtime.
static const std::set<std::string> kOloPropertySetterMcpComponents = {
    "AudioSourceComponent",
    "MaterialComponent",
    "TransformComponent",
};

// The C++ type MakeSetterField<C, F> should use for a PropType from the OLO_PROPERTY
// scan. U64 maps to AssetHandle (== UUID), NOT a raw 64-bit integer:
// McpGenericFieldWrite.h's CoerceJson/FieldToJson only support a 64-bit field via the
// UUID specialisation (a decimal-digit JSON string, matching entity-UUID's own JSON
// contract — a raw u64 would exceed JSON's safe-integer range). Every current
// OLO_PROPERTY(Type = "ulong") property IS an asset handle (AudioSourceComponent's
// SoundConfigHandle converts through AssetHandle(u64)/static_cast<u64> in its Get/Set
// expressions already); this emitter is scoped to a small allowlist (see above), so
// that assumption doesn't need re-deriving from the property's Get/Set text.
// PropType::String is intentionally unmapped here: no allowlisted component has a
// private OLO_PROPERTY string today, and MakeSetterField's std::string-by-const-ref
// getFn/setFn signature would need its own (untested) codegen path — add it when a
// real property needs it, not speculatively.
static std::string McpSetterCppType(PropType t)
{
    switch (t)
    {
        case PropType::Float:
            return "float";
        case PropType::Bool:
            return "bool";
        case PropType::Int:
            return "int";
        case PropType::UInt:
            return "unsigned int";
        case PropType::U64:
            return "AssetHandle";
        case PropType::Vec2:
            return "glm::vec2";
        case PropType::Vec3:
            return "glm::vec3";
        case PropType::Vec4:
            return "glm::vec4";
        default:
            return "";
    }
}

// Emit the setter-based MCP registry entries (kOloPropertySetterMcpComponents
// above), appended to the same McpFieldRegistry.Generated.inl body as
// EmitMcpFieldRegistry's plain-field entries. `fieldScan` is CollectComponentFields'
// output, consulted ONLY for dedup: a property whose script name is ALSO an
// MCP-editable field there (the plain member/nested-member scan already reaches it)
// is skipped here rather than double-registered. Returns the number of (component,
// field) pairs emitted, added to EmitMcpFieldRegistry's own count by the caller.
static std::size_t EmitMcpSetterFields(ChunkWriter& writer, const std::vector<ComponentDef>& components,
                                       const std::map<std::string, ComponentSerInfo>& fieldScan)
{
    std::size_t emitted = 0;
    for (auto const& comp : components)
    {
        if (!kOloPropertySetterMcpComponents.contains(comp.name))
            continue;
        if (kComponentsNotFieldEditable.contains(comp.name))
            continue;

        const ComponentSerInfo* scanned = nullptr;
        if (auto it = fieldScan.find(comp.name); it != fieldScan.end())
            scanned = &it->second;

        std::ostringstream body;
        const std::size_t before = emitted;
        for (auto const& prop : comp.properties)
        {
            // Dedup: already reachable via the plain field scan — don't register twice.
            if (scanned != nullptr &&
                std::any_of(scanned->fields.begin(), scanned->fields.end(), [&](const SerField& f)
                            { return f.key == prop.scriptName && IsMcpEditableField(f); }))
            {
                continue;
            }

            const std::string cppType = McpSetterCppType(prop.type);
            if (cppType.empty())
            {
                std::cerr << "WARNING: OloHeaderTool MCP setter emitter: " << comp.name << "::"
                          << prop.scriptName << " has a type not yet supported by MakeSetterField — skipped\n";
                continue;
            }

            // Same {v} substitution EmitCppBindings uses for the scripting glue, so the
            // MCP write path and the Lua/C# path execute IDENTICAL setter logic.
            const std::string getExpr = prop.customGet.empty() ? ("comp." + prop.cppField) : prop.customGet;
            const std::string setExpr = ReplaceAll(
                prop.customSet.empty() ? ("comp." + prop.cppField + " = {v}") : prop.customSet, "{v}", "v");

            body << "registry.push_back(MakeSetterField<" << comp.name << ", " << cppType << ">(\n";
            body << "    \"" << comp.name << "\", \"" << prop.scriptName << "\",\n";
            body << "    [](const " << comp.name << "& comp) -> " << cppType << " { return (" << getExpr << "); },\n";
            body << "    [](" << comp.name << "& comp, const " << cppType << "& v)\n";
            body << "    {\n";
            EmitStatements(body, "        ", setExpr);
            body << "    }";
            if (!prop.mcpMin.empty() || !prop.mcpMax.empty())
                body << ", FieldRange{ " << (prop.mcpMin.empty() ? "std::nullopt" : "std::optional<double>(" + prop.mcpMin + ")")
                     << ", " << (prop.mcpMax.empty() ? "std::nullopt" : "std::optional<double>(" + prop.mcpMax + ")") << " }";
            body << "));\n";
            ++emitted;
        }
        if (emitted == before)
            continue;
        writer.AddBlock("// " + comp.name + " (OLO_PROPERTY setter-based — private authored fields)\n" +
                            body.str() + "\n",
                        emitted - before);
    }
    return emitted;
}

// ─── C++ Mono Bindings Emitter ──────────────────────────────────────────────────

// The getter half of one OLO_PROPERTY binding: scalars return by value, a
// std::string returns a MonoString* built with ScriptEngine::CreateString, and a
// glm vector is written through an out-pointer. Shared by engine mode
// (EmitCppBindings, which follows it with the setter) and module mode (issue #1731,
// which emits getters ONLY — C# never writes a game module's state), so the two
// cannot drift on the calling convention the C# side is generated against.
//
// `linkage` is prefixed to the definition ("static " in ScriptGlue.cpp, nothing
// inside the module file's anonymous namespace); `componentType` is how the
// definition spells the component, which module mode namespace-qualifies.
// `constComponent`: bind the component as `auto const&` (module mode). A module's
// C# surface is read-only, so even a custom `Get=` expression must not be able to
// change the component (`Get = "++comp.Rate"` would write state on a property
// read). Engine mode keeps its mutable binding and its byte-identical output.
static void EmitCppGetter(std::ostream& out, const std::string& indent, const std::string& linkage,
                          const std::string& funcName, const std::string& componentType, const PropertyDef& prop,
                          bool constComponent = false)
{
    const bool isString = prop.type == PropType::String;
    const bool scalar = IsScalar(prop.type);

    if (isString)
        out << indent << linkage << "MonoString* " << funcName << "(UUID entityID)\n";
    else if (scalar)
        out << indent << linkage << CppReturnType(prop.type) << " " << funcName << "(UUID entityID)\n";
    else
        out << indent << linkage << "void " << funcName << "(UUID entityID, " << GlmType(prop.type) << "* outValue)\n";

    out << indent << "{\n";
    out << indent << "    Scene* scene = ScriptEngine::GetSceneContext();\n";
    out << indent << "    OLO_CORE_ASSERT(scene);\n";
    out << indent << "    Entity entity = scene->GetEntityByUUID(entityID);\n";
    out << indent << "    OLO_CORE_ASSERT(entity);\n";
    out << indent << "    auto" << (constComponent ? " const" : "") << "& comp = entity.GetComponent<" << componentType << ">();\n";

    if (isString)
    {
        if (prop.customGet.empty())
            out << indent << "    return ScriptEngine::CreateString(comp." << prop.cppField << ".c_str());\n";
        else
            out << indent << "    return ScriptEngine::CreateString((" << prop.customGet << ").c_str());\n";
    }
    else if (scalar)
    {
        if (prop.customGet.empty())
            out << indent << "    return comp." << prop.cppField << ";\n";
        else
            out << indent << "    return " << prop.customGet << ";\n";
    }
    else
    {
        if (prop.customGet.empty())
            out << indent << "    *outValue = comp." << prop.cppField << ";\n";
        else
            out << indent << "    *outValue = " << prop.customGet << ";\n";
    }

    out << indent << "}\n\n";
}

static void EmitCppBindings(std::ostream& out, const std::vector<ComponentDef>& components)
{
    out << "// Auto-generated by OloHeaderTool — DO NOT EDIT MANUALLY\n";
    out << "// Re-generate with: cmake --build build --target GenerateBindings\n\n";

    for (auto const& comp : components)
    {
        out << "///////////////////////////////////////////////////////////////////////////////////////////\n";
        out << "// " << comp.name << std::string(std::max(0, 85 - 7 - static_cast<int>(comp.name.size())), ' ')
            << " //\n";
        out << "///////////////////////////////////////////////////////////////////////////////////////////\n\n";

        for (auto const& prop : comp.properties)
        {
            std::string funcBase = comp.name + "_Get" + prop.scriptName;
            std::string funcSet = comp.name + "_Set" + prop.scriptName;
            bool scalar = IsScalar(prop.type);
            bool isString = prop.type == PropType::String;

            // --- Getter ---
            EmitCppGetter(out, "", "static ", funcBase, comp.name, prop);

            // --- Setter ---
            if (isString)
            {
                out << "static void " << funcSet << "(UUID entityID, MonoString* value)\n";
                out << "{\n";
                out << "    Scene* scene = ScriptEngine::GetSceneContext();\n";
                out << "    OLO_CORE_ASSERT(scene);\n";
                out << "    Entity entity = scene->GetEntityByUUID(entityID);\n";
                out << "    OLO_CORE_ASSERT(entity);\n";
                out << "    if (!value)\n";
                out << "        return;\n";
                out << "    auto& comp = entity.GetComponent<" << comp.name << ">();\n";

                if (prop.customSet.empty())
                    out << "    comp." << prop.cppField << " = Utils::MonoStringToString(value);\n";
                else
                {
                    out << "    std::string converted = Utils::MonoStringToString(value);\n";
                    std::string expr = ReplaceAll(prop.customSet, "{v}", "converted");
                    EmitStatements(out, "    ", expr);
                }

                out << "}\n\n";
            }
            else if (scalar)
            {
                out << "static void " << funcSet << "(UUID entityID, " << CppReturnType(prop.type) << " value)\n";
                out << "{\n";
                out << "    Scene* scene = ScriptEngine::GetSceneContext();\n";
                out << "    OLO_CORE_ASSERT(scene);\n";
                out << "    Entity entity = scene->GetEntityByUUID(entityID);\n";
                out << "    OLO_CORE_ASSERT(entity);\n";

                // Guard against NaN/Inf for floating-point scalars
                if (prop.type == PropType::Float)
                {
                    out << "    if (!std::isfinite(value))\n";
                    out << "        return;\n";
                }

                out << "    auto& comp = entity.GetComponent<" << comp.name << ">();\n";

                if (prop.customSet.empty())
                    out << "    comp." << prop.cppField << " = value;\n";
                else
                {
                    std::string expr = ReplaceAll(prop.customSet, "{v}", "value");
                    EmitStatements(out, "    ", expr);
                }

                out << "}\n\n";
            }
            else
            {
                std::string glm = GlmType(prop.type);
                out << "static void " << funcSet << "(UUID entityID, " << glm << " const* value)\n";
                out << "{\n";
                out << "    Scene* scene = ScriptEngine::GetSceneContext();\n";
                out << "    OLO_CORE_ASSERT(scene);\n";
                out << "    Entity entity = scene->GetEntityByUUID(entityID);\n";
                out << "    OLO_CORE_ASSERT(entity);\n";
                out << "    auto& comp = entity.GetComponent<" << comp.name << ">();\n";

                // Guard against NaN/Inf in any vector component
                out << "    for (glm::length_t i = 0; i < value->length(); ++i)\n";
                out << "        if (!std::isfinite((*value)[i]))\n";
                out << "            return;\n";

                if (prop.customSet.empty())
                    out << "    comp." << prop.cppField << " = *value;\n";
                else
                {
                    std::string expr = ReplaceAll(prop.customSet, "{v}", "*value");
                    EmitStatements(out, "    ", expr);
                }

                out << "}\n\n";
            }
        }
    }
}

// ─── C++ Registrations Emitter ──────────────────────────────────────────────────

static void EmitCppRegistrations(std::ostream& out, const std::vector<ComponentDef>& components)
{
    out << "// Auto-generated by OloHeaderTool — DO NOT EDIT MANUALLY\n\n";

    for (auto const& comp : components)
    {
        out << "// " << comp.name << "\n";
        for (auto const& prop : comp.properties)
        {
            out << "OLO_ADD_INTERNAL_CALL(" << comp.name << "_Get" << prop.scriptName << ");\n";
            out << "OLO_ADD_INTERNAL_CALL(" << comp.name << "_Set" << prop.scriptName << ");\n";
        }
        out << "\n";
    }
}

// ─── C# Components Emitter ─────────────────────────────────────────────────────

static void EmitCsComponents(std::ostream& out, const std::vector<ComponentDef>& components)
{
    out << "// Auto-generated by OloHeaderTool — DO NOT EDIT MANUALLY\n\n";
    out << "namespace OloEngine\n{\n";

    for (auto const& comp : components)
    {
        out << "\tpublic partial class " << comp.name << " : Component\n";
        out << "\t{\n";

        for (size_t i = 0; i < comp.properties.size(); ++i)
        {
            auto const& prop = comp.properties[i];
            std::string cs = CsType(prop.type);

            if (bool scalar = IsScalar(prop.type); scalar || prop.type == PropType::String)
            {
                out << "\t\tpublic " << cs << " " << prop.scriptName << "\n";
                out << "\t\t{\n";
                out << "\t\t\tget => InternalCalls." << comp.name << "_Get" << prop.scriptName << "(Entity.ID);\n";
                out << "\t\t\tset => InternalCalls." << comp.name << "_Set" << prop.scriptName << "(Entity.ID, value);\n";
                out << "\t\t}\n";
            }
            else
            {
                out << "\t\tpublic " << cs << " " << prop.scriptName << "\n";
                out << "\t\t{\n";
                out << "\t\t\tget\n";
                out << "\t\t\t{\n";
                out << "\t\t\t\tInternalCalls." << comp.name << "_Get" << prop.scriptName
                    << "(Entity.ID, out " << cs << " value);\n";
                out << "\t\t\t\treturn value;\n";
                out << "\t\t\t}\n";
                out << "\t\t\tset => InternalCalls." << comp.name << "_Set" << prop.scriptName
                    << "(Entity.ID, ref value);\n";
                out << "\t\t}\n";
            }

            if (i + 1 < comp.properties.size())
                out << "\n";
        }

        out << "\t}\n\n";
    }

    out << "}\n";
}

// ─── C# InternalCalls Emitter ──────────────────────────────────────────────────

static void EmitCsInternalCalls(std::ostream& out, const std::vector<ComponentDef>& components)
{
    out << "// Auto-generated by OloHeaderTool — DO NOT EDIT MANUALLY\n\n";
    out << "using System.Runtime.CompilerServices;\n\n";
    out << "namespace OloEngine\n{\n";
    out << "\tpublic static partial class InternalCalls\n";
    out << "\t{\n";

    for (auto const& comp : components)
    {
        out << "\t\t#region " << comp.name << "\n";

        for (auto const& prop : comp.properties)
        {
            std::string cs = CsType(prop.type);
            bool scalar = IsScalar(prop.type);

            if (scalar || prop.type == PropType::String)
            {
                out << "\t\t[MethodImpl(MethodImplOptions.InternalCall)]\n";
                out << "\t\tinternal static extern " << cs << " " << comp.name
                    << "_Get" << prop.scriptName << "(ulong entityID);\n";
                out << "\t\t[MethodImpl(MethodImplOptions.InternalCall)]\n";
                out << "\t\tinternal static extern void " << comp.name
                    << "_Set" << prop.scriptName << "(ulong entityID, " << cs << " value);\n";
            }
            else
            {
                out << "\t\t[MethodImpl(MethodImplOptions.InternalCall)]\n";
                out << "\t\tinternal static extern void " << comp.name
                    << "_Get" << prop.scriptName << "(ulong entityID, out " << cs << " value);\n";
                out << "\t\t[MethodImpl(MethodImplOptions.InternalCall)]\n";
                out << "\t\tinternal static extern void " << comp.name
                    << "_Set" << prop.scriptName << "(ulong entityID, ref " << cs << " value);\n";
            }
        }

        out << "\t\t#endregion\n\n";
    }

    out << "\t}\n}\n";
}

// ─── File Writing Helper ────────────────────────────────────────────────────────

enum class WriteResult
{
    Unchanged,
    Written,
    Failed
};

// This process's id, as a filename-safe string. Used only to keep two concurrent
// tool processes off each other's temp files — see WriteIfChanged.
static std::string CurrentProcessId()
{
#ifdef _WIN32
    return std::to_string(_getpid());
#else
    return std::to_string(::getpid());
#endif
}

static WriteResult WriteIfChanged(const fs::path& path, const std::string& content)
{
    // Normalize: ensure content ends with exactly one newline
    std::string normalized = content;
    while (!normalized.empty() && normalized.back() == '\n')
        normalized.pop_back();
    normalized.push_back('\n');

    // Read existing file
    if (fs::exists(path))
    {
        if (std::ifstream existing(path); existing.is_open())
        {
            std::string old((std::istreambuf_iterator<char>(existing)),
                            std::istreambuf_iterator<char>());
            if (old == normalized)
                return WriteResult::Unchanged;
        }
    }

    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec)
    {
        std::cerr << "ERROR: Failed to create directories for " << path << ": " << ec.message() << "\n";
        return WriteResult::Failed;
    }

    // Write-to-temp-then-rename rather than writing in place (issue #758).
    //
    // Every build tree — build/ (msvc) and build-clang/ (clangcl) — runs this
    // tool against the SAME source tree, so two of them can be writing the same
    // .inl at the same moment. Writing in place made that a hard failure and,
    // worse, a *partial* one: CLAUDE.md documents both `CUSTOMBUILD : error :
    // Failed to open "...McpFieldRegistry.Generated.inl" for writing` and the
    // quieter case where the other tree compiles a half-written file.
    //
    // A rename is an atomic replace on both Windows (MoveFileEx) and POSIX, so a
    // reader now sees either the complete old file or the complete new one, never
    // a truncated one. Both trees generate identical content, so whichever lands
    // last is correct either way. The temp lives beside the target because rename
    // is only atomic within one filesystem.
    //
    // The temp name carries this process's id, because the concurrent case above is
    // exactly two SEPARATE tool processes. With a fixed suffix both would open the
    // same `<name>.oht-tmp`, interleave their writes into it, and each rename that
    // shared half-written file over the target — reintroducing the corruption this
    // whole dance exists to prevent, only harder to spot. The suffix still ENDS in
    // `.oht-tmp` so the `*.oht-tmp` .gitignore rule keeps covering it.
    const fs::path tempPath =
        path.parent_path() / (path.filename().string() + "." + CurrentProcessId() + ".oht-tmp");
    {
        // Text mode, exactly as the in-place write was: on Windows that means the
        // generated files keep their CRLF line endings. Switching to binary here
        // would silently rewrite all fifteen tracked artefacts to LF.
        std::ofstream out(tempPath);
        if (!out.is_open())
        {
            std::cerr << "ERROR: Failed to open " << tempPath << " for writing\n";
            return WriteResult::Failed;
        }
        out << normalized;
        out.flush();
        if (!out.good())
        {
            std::cerr << "ERROR: Failed to write to " << tempPath << "\n";
            out.close();
            fs::remove(tempPath, ec);
            return WriteResult::Failed;
        }
    }

    fs::rename(tempPath, path, ec);
    if (ec)
    {
        std::cerr << "ERROR: Failed to replace " << path << " with " << tempPath << ": "
                  << ec.message() << "\n";
        std::error_code cleanupEc;
        fs::remove(tempPath, cleanupEc);
        return WriteResult::Failed;
    }
    return WriteResult::Written;
}

// ─── Depfile / Stamp (build-graph integration, issue #758) ─────────────────────

// Escape one path for the Make-style depfile grammar CMake documents for
// `add_custom_command(DEPFILE)`: a space becomes "\ ". Paths are emitted with
// forward slashes (see DepPath), so no backslash ever reaches this function as a
// directory separator — which matters, because a backslash is simultaneously the
// grammar's escape character.
//
// '#' and '$' are deliberately NOT escaped here: they are never emitted at all.
// See IsDepfileRepresentable.
static std::string EscapeDepfilePath(const std::string& path)
{
    std::string out;
    out.reserve(path.size() + 8);
    for (char c : path)
    {
        if (c == ' ')
            out += "\\ ";
        else
            out.push_back(c);
    }
    return out;
}

// Whether a path can survive the trip from this depfile into the build tool's
// dependency database. It cannot if it contains '#' or '$'.
//
// This is worth stating in full, because the failure is completely invisible. The
// depfile grammar escapes those two as "\#" and "$$"; ninja's own depfile parser
// handles both correctly, and so does CMake's depfile *reader*. But CMake's
// `cmake_transform_depfile` un-escapes them on read and does NOT re-escape them on
// write. Ninja then reads the bare '#' as a token terminator and splits the path:
//
//     .../Scripting/C#/ScriptGlue.h   ->   ".../Scripting/C"  +  "/ScriptGlue.h"
//
// Neither fragment exists, so ninja considers the edge dirty forever and codegen
// re-runs on EVERY build — no error, no warning, nothing pointing at the path.
// Measured against CMake 4.2 + Ninja Multi-Config; no escaping on this side can
// avoid it, since the un-escape happens after we hand the file over. The Visual
// Studio generator's MSBuildAdditionalInputs transform emits a ';'-separated list
// and is unaffected, but the tool cannot know which generator invoked it, so it
// declines uniformly.
//
// Silently dropping such a path would be a dependency hole — exactly what this
// depfile exists to close — so WriteDepfile reports every path it drops, and
// tools/OloHeaderTool/CMakeLists.txt re-adds them as explicit DEPENDS.
static bool IsDepfileRepresentable(const std::string& path)
{
    return path.find('#') == std::string::npos && path.find('$') == std::string::npos;
}

// Write the depfile: one rule, one target (the stamp — the custom command's only
// declared OUTPUT), listing every header read.
//
// One target, not fifteen, is deliberate. Ninja checks that the depfile's FIRST
// target matches the edge's first output and quietly marks the edge dirty when it
// doesn't — which presents as "codegen re-runs on every build" with no diagnostic
// at all. A single stamp removes the chance of that mismatch.
//
// Written unconditionally (not via WriteIfChanged): ninja consumes and may delete
// the depfile after folding it into its deps log, so "already up to date" is not a
// meaningful state for this file.
//
// `omittedPathsNote` finishes the sentence that reports the paths the depfile cannot
// carry (IsDepfileRepresentable): who tracks them instead differs per mode.
static bool WriteDepfile(const fs::path& depfilePath, const fs::path& stampPath, const char* omittedPathsNote)
{
    std::error_code ec;
    fs::create_directories(depfilePath.parent_path(), ec);
    if (ec)
    {
        std::cerr << "ERROR: Failed to create directories for " << depfilePath << ": " << ec.message() << "\n";
        return false;
    }

    std::ofstream out(depfilePath, std::ios::binary);
    if (!out.is_open())
    {
        std::cerr << "ERROR: Failed to open depfile " << depfilePath << " for writing\n";
        return false;
    }

    std::vector<std::string> dropped;
    std::size_t emittedFiles = 0;

    out << EscapeDepfilePath(DepPath(stampPath)) << ":";
    for (auto const& file : g_ScannedFiles)
    {
        const std::string path = DepPath(file);
        if (!IsDepfileRepresentable(path))
        {
            dropped.push_back(path);
            continue;
        }
        out << " \\\n  " << EscapeDepfilePath(path);
        ++emittedFiles;
    }
    out << "\n";

    out.flush();
    if (!out.good())
    {
        std::cerr << "ERROR: Failed to write depfile " << depfilePath << "\n";
        return false;
    }
    std::cout << "OloHeaderTool: depfile — " << emittedFiles << " headers -> " << depfilePath << "\n";
    if (!dropped.empty())
    {
        // Not an error: the build is still correct, because CMakeLists.txt lists
        // these as explicit DEPENDS. Reported so the gap is never invisible if
        // that pairing is ever dropped — see IsDepfileRepresentable.
        std::cout << "OloHeaderTool: depfile — " << dropped.size()
                  << " path(s) omitted (a '#' or '$' cannot survive CMake's depfile transform); "
                  << omittedPathsNote << ":\n";
        for (auto const& path : dropped)
            std::cout << "    " << path << "\n";
    }
    return true;
}

// Refresh the stamp — the custom command's declared OUTPUT, written only on a
// fully successful run so a failure leaves the rule dirty and re-runs next build.
//
// The stamp exists because the generated files themselves are written only when
// their CONTENT changes (WriteIfChanged), which is what keeps a header edit from
// recompiling the whole engine through Components.h. That same property makes
// them unusable as build-graph outputs: an unchanged output stays older than the
// input that triggered the run, so the rule would never settle and the scan would
// re-run on every build forever. The stamp is the one thing that is always newer.
static bool WriteStamp(const fs::path& stampPath)
{
    std::error_code ec;
    fs::create_directories(stampPath.parent_path(), ec);
    if (ec)
    {
        std::cerr << "ERROR: Failed to create directories for " << stampPath << ": " << ec.message() << "\n";
        return false;
    }

    std::ofstream out(stampPath, std::ios::binary | std::ios::trunc);
    if (!out.is_open())
    {
        std::cerr << "ERROR: Failed to open stamp " << stampPath << " for writing\n";
        return false;
    }
    out << "OloHeaderTool codegen stamp — see tools/OloHeaderTool/CMakeLists.txt\n";
    out.flush();
    if (!out.good())
    {
        std::cerr << "ERROR: Failed to write stamp " << stampPath << "\n";
        return false;
    }
    return true;
}

// The build-graph bookkeeping every exit path of both modes ends on. The depfile is
// written even on failure — it is what tells the build tool to try again — while
// the stamp is written only on success. Returns the process exit code.
static int FinishBuildGraphOutputs(const fs::path& depfilePath, const fs::path& stampPath, bool errors,
                                   const char* omittedPathsNote)
{
    if (!depfilePath.empty() && !WriteDepfile(depfilePath, stampPath, omittedPathsNote))
        errors = true;
    if (!errors && !stampPath.empty() && !WriteStamp(stampPath))
        errors = true;
    return errors ? 1 : 0;
}

// ─── Main ───────────────────────────────────────────────────────────────────────

// Emit the AllComponents tuple to <scene_out_dir>/AllComponents.Generated.inl,
// reporting the outcome. Returns false on a write failure.
static bool WriteAllComponentsTuple(const fs::path& sceneOutDir, const std::set<std::string>& componentStructs)
{
    std::ostringstream ss;
    EmitAllComponentsTuple(ss, componentStructs);
    auto path = sceneOutDir / "AllComponents.Generated.inl";
    switch (WriteIfChanged(path, ss.str()))
    {
        case WriteResult::Written:
            std::cout << "  Wrote " << path << "\n";
            return true;
        case WriteResult::Unchanged:
            std::cout << "  " << path << " (unchanged)\n";
            return true;
        case WriteResult::Failed:
            std::cerr << "  FAILED " << path << "\n";
            return false;
    }
    return false;
}

// Report a single WriteIfChanged outcome; returns false only on a write failure.
static bool ReportWrite(const fs::path& path, const std::string& content)
{
    switch (WriteIfChanged(path, content))
    {
        case WriteResult::Written:
            std::cout << "  Wrote " << path << "\n";
            return true;
        case WriteResult::Unchanged:
            std::cout << "  " << path << " (unchanged)\n";
            return true;
        case WriteResult::Failed:
            std::cerr << "  FAILED " << path << "\n";
            return false;
    }
    return false;
}

static bool WriteComponentTypeVisitor(const fs::path& sceneOutDir, const std::set<std::string>& componentStructs)
{
    std::ostringstream output;
    EmitComponentTypeVisitor(output, componentStructs);
    return ReportWrite(sceneOutDir / "ComponentTypes.Generated.inl", output.str());
}

// Emit the save-game capture/restore enumeration lists to
// <savegame_out_dir>/SaveGameComponent{Capture,Restore}.Generated.inl.
// Returns false on a write failure. Both lists are always written (no
// short-circuit) so a single failure still reports the other file's outcome.
static bool WriteSaveGameComponentLists(const fs::path& saveGameOutDir, const std::set<std::string>& componentStructs)
{
    std::ostringstream captureSs;
    EmitSaveGameCaptureList(captureSs, componentStructs);
    const bool captureOk = ReportWrite(saveGameOutDir / "SaveGameComponentCapture.Generated.inl", captureSs.str());

    std::ostringstream restoreSs;
    EmitSaveGameRestoreList(restoreSs, componentStructs);
    const bool restoreOk = ReportWrite(saveGameOutDir / "SaveGameComponentRestore.Generated.inl", restoreSs.str());

    return captureOk && restoreOk;
}

// Emit the Scene OnComponent{Added,Removed} no-op lists to
// <scene_out_dir>/OnComponent{Added,Removed}.Generated.inl (the same Scene/Generated
// dir as the AllComponents tuple). Returns false on a write failure. Both lists are
// always written (no short-circuit) so a single failure still reports the other.
static bool WriteSceneComponentHandlerLists(const fs::path& sceneOutDir, const std::set<std::string>& componentStructs)
{
    std::ostringstream addedSs;
    EmitOnComponentAddedNoops(addedSs, componentStructs);
    const bool addedOk = ReportWrite(sceneOutDir / "OnComponentAdded.Generated.inl", addedSs.str());

    std::ostringstream removedSs;
    EmitOnComponentRemovedNoops(removedSs, componentStructs);
    const bool removedOk = ReportWrite(sceneOutDir / "OnComponentRemoved.Generated.inl", removedSs.str());

    return addedOk && removedOk;
}

// Emit the scene-serializer per-component serialize/deserialize blocks to
// <scene_out_dir>/Scene{Serialize,Deserialize}Components.Generated.inl (the same
// Scene/Generated dir as the tuple), #include'd by SceneSerializer.cpp. Returns
// false on a write failure OR if the field scan produced zero auto-serializable
// components — an empty file would silently drop the hand-written blocks that were
// migrated into it, so (like the empty-tuple guard) we refuse and fail loudly.
static bool WriteSceneSerializerBlocks(const fs::path& sceneOutDir, const std::map<std::string, ComponentSerInfo>& componentFields)
{
    size_t trivialEmitted = 0;
    for (auto const& [name, info] : componentFields)
    {
        if (info.trivial && !kComponentsCustomSerialize.contains(name))
            ++trivialEmitted;
    }
    if (trivialEmitted == 0)
    {
        std::cerr << "ERROR: scene-serializer codegen found 0 auto-serializable components — "
                     "the field parser almost certainly broke. Refusing to overwrite "
                     "Scene{Serialize,Deserialize}Components.Generated.inl with empty blocks "
                     "(would silently drop the migrated hand-written serialization).\n";
        return false;
    }
    std::cout << "OloHeaderTool: scene-serializer codegen — " << trivialEmitted
              << " auto-serializable components ("
              << kComponentsCustomSerialize.size() << " trivial components kept hand-written)\n";

    std::ostringstream serSs;
    EmitSceneSerializeBlocks(serSs, componentFields);
    const bool serOk = ReportWrite(sceneOutDir / "SceneSerializeComponents.Generated.inl", serSs.str());

    std::ostringstream deserSs;
    EmitSceneDeserializeBlocks(deserSs, componentFields);
    const bool deserOk = ReportWrite(sceneOutDir / "SceneDeserializeComponents.Generated.inl", deserSs.str());

    // ── Binary scene-sidecar codegen (issue #525) — same covered set, typed
    //    binary read/write. The ComponentId space was checked for collisions by
    //    CheckSceneBinaryComponentIds before main() wrote anything.
    std::ostringstream binWriteSs;
    EmitSceneBinaryWriteBlocks(binWriteSs, componentFields);
    const bool binWriteOk = ReportWrite(sceneOutDir / "SceneBinaryWriteComponents.Generated.inl", binWriteSs.str());

    std::ostringstream binReadSs;
    EmitSceneBinaryReadBlocks(binReadSs, componentFields);
    const bool binReadOk = ReportWrite(sceneOutDir / "SceneBinaryReadComponents.Generated.inl", binReadSs.str());

    std::ostringstream binCoveredSs;
    EmitSceneBinaryCoveredIds(binCoveredSs, componentFields);
    const bool binCoveredOk = ReportWrite(sceneOutDir / "SceneBinaryCoveredComponents.Generated.inl", binCoveredSs.str());

    return serOk && deserOk && binWriteOk && binReadOk && binCoveredOk;
}

// Guard the .scenebin ComponentId space against a hash collision (an FNV-1a-32
// clash between two binary-covered component names, or with the hand-written
// TransformComponent block's id): a clash would silently misdispatch one
// component's bytes as another's. Run by main() BEFORE any generated file is
// written, so a collision fails the build with every tracked file as it was,
// instead of after the tuple and the YAML blocks had already been regenerated.
static bool CheckSceneBinaryComponentIds(const std::map<std::string, ComponentSerInfo>& componentFields)
{
    std::map<std::uint32_t, std::string> binIds;
    binIds.emplace(SceneBinComponentId("TransformComponent"), "TransformComponent (hand-written)");
    for (auto const& [name, info] : componentFields)
    {
        if (!info.trivial || kComponentsCustomSerialize.contains(name))
            continue;
        const std::uint32_t id = SceneBinComponentId(name);
        if (auto [it, inserted] = binIds.emplace(id, name); !inserted)
        {
            std::cerr << "ERROR: .scenebin ComponentId FNV-1a-32 collision (0x" << std::hex << id << std::dec
                      << ") between '" << name << "' and '" << it->second
                      << "'. Rename one component or switch the id hash. Nothing was written.\n";
            return false;
        }
    }
    return true;
}

// Emit the MCP generic-field-write registry to
// <mcp_out_dir>/McpFieldRegistry.Generated.inl, #include'd by
// OloEditor/src/MCP/McpGenericFieldWrite.h inside BuildRegistry(). Same
// non-empty guard as every other list: an empty registry would silently strip
// EVERY writable field from `olo_entity_set_field` (the tool would still answer,
// just refuse everything) — refuse and fail the build loudly instead.
static bool WriteMcpFieldRegistry(const fs::path& mcpOutDir, const std::map<std::string, ComponentSerInfo>& componentFields,
                                  const std::vector<ComponentDef>& properties)
{
    std::ostringstream ss;
    ChunkWriter writer(ss, "FieldEntry");
    std::size_t emitted = EmitMcpFieldRegistry(writer, ss, componentFields);
    // Setter-based entries (OLO_PROPERTY reuse, issue #607's AudioSourceComponent
    // slice) — a small allowlisted addition on top of the plain field scan above;
    // see EmitMcpSetterFields' own comment for why it isn't every OLO_PROPERTY
    // component. Appended as its own section so the two codegen sources stay
    // visually distinguishable in the generated .inl.
    emitted += EmitMcpSetterFields(writer, properties, componentFields);
    writer.Finish();
    if (emitted == 0)
    {
        std::cerr << "ERROR: MCP field-registry codegen found 0 writable component fields — "
                     "the field parser almost certainly broke. Refusing to overwrite "
                     "McpFieldRegistry.Generated.inl with an empty registry.\n";
        return false;
    }
    std::cout << "OloHeaderTool: MCP field registry — " << emitted << " writable fields ("
              << kComponentsNotFieldEditable.size() << " runtime-only components excluded)\n";
    return ReportWrite(mcpOutDir / "McpFieldRegistry.Generated.inl", ss.str());
}

// ════════════════════════════════════════════════════════════════════════════
// Visual-script component-field registry codegen (issue #793)
//
// The `Component.GetField` / `Component.SetField` nodes address an arbitrary
// component field by two runtime strings. That needs a name -> typed-accessor
// table that lives in the ENGINE, not the editor: a graph runs in OloRuntime and
// OloServer, neither of which links OloEditor, so the MCP registry
// (McpFieldRegistry.Generated.inl, above) cannot serve — it is the same idea one
// layer up, and #793 called for exactly this sibling.
//
// Same input scan (CollectComponentFields), same exclusion set, same clamp
// bounds, same nested-record descent. What differs is only the value domain:
// MCP coerces to and from JSON, this coerces to and from PinValue, whose type
// set (PinType) is narrower. Two consequences worth stating because they are the
// only real design content here:
//
//   * PinType has no unsigned 64-bit member, so a plain u64 field is skipped
//     rather than silently truncated into an i64 Int pin.
//   * PinType DOES distinguish an asset reference from an entity reference,
//     while PropType does not — SceneSerType folds both `AssetHandle` and `UUID`
//     onto PropType::AssetHandle because scene YAML round-trips them identically.
//     SerField::cppType carries the written spelling so the two can be told
//     apart here. Getting this wrong would hand a graph author an Asset pin for
//     what is really an entity reference, and CheckLinkCompatibility would then
//     cheerfully accept a wire the runtime can never satisfy.
// ════════════════════════════════════════════════════════════════════════════

// The PinType a field is exposed as, or nullopt when visual scripting has no
// shape for it. Returns the PinType ENUMERATOR NAME, which the OLO_VSF_* macros
// paste after `PinType::` — so a typo here is a compile error in the generated
// file, not a wrong pin at runtime.
static std::optional<std::string> VisualScriptPinType(const SerField& f)
{
    if (f.isVector || f.isSet || f.isMap)
        return std::nullopt; // no static field name for a container element

    switch (f.type)
    {
        case PropType::Bool:
            return "Bool";
        // Every integral width, and an enum, lands on the single Int pin (i64).
        // The setter casts back through decltype(member), so an out-of-range
        // write to a narrow field is caught by the range guard rather than by a
        // silent narrowing.
        case PropType::Int:
        case PropType::UInt:
        case PropType::SmallInt:
        case PropType::SmallUInt:
        case PropType::Enum:
            return "Int";
        case PropType::Float:
            return "Float";
        case PropType::Vec2:
            return "Vec2";
        case PropType::Vec3:
            return "Vec3";
        case PropType::Vec4:
            return "Vec4";
        case PropType::String:
            return "String";
        case PropType::AssetHandle:
            // The one place PropType is lossy in a way that matters — see this
            // section's header comment. An unrecognised spelling is skipped
            // rather than guessed: a wrong pin kind here is invisible until a
            // graph silently fails to resolve at runtime.
            if (f.cppType == "AssetHandle")
                return "Asset";
            if (f.cppType == "UUID")
                return "Entity";
            return std::nullopt;
        default:
            // U64, IVec*, Quat, Mat*, Struct (descended into separately), Ref<T>.
            return std::nullopt;
    }
}

static std::string VisualScriptBound(const std::optional<std::string>& expr)
{
    return expr ? ("OLO_VSF_BOUND(" + *expr + ")") : std::string("OLO_VSF_NO_BOUND");
}

static void EmitVisualScriptFieldsRecursive(std::ostream& out, const std::string& component,
                                            const std::vector<SerField>& fields,
                                            const std::string& keyPrefix, const std::string& memberPrefix,
                                            int depth, std::size_t& emitted);

// Emit the registry body #include'd (at anonymous-namespace scope) by
// ComponentFieldRegistry.cpp. Returns the number of (component, field) pairs.
static std::size_t EmitVisualScriptFieldRegistry(ChunkWriter& writer, std::ostream& header,
                                                 const std::map<std::string, ComponentSerInfo>& comps)
{
    header << "// Auto-generated by OloHeaderTool — DO NOT EDIT MANUALLY\n";
    header << "// Re-generate with: cmake --build build --target GenerateBindings\n";
    header << "//\n";
    header << "// The engine-side component-field registry behind the visual-script\n";
    header << "// `Component.GetField` / `Component.SetField` nodes (issue #793). One entry\n";
    header << "// per public data member of every `struct *Component` under OloEngine/src\n";
    header << "// that has a PinType shape, minus the runtime-only components in the\n";
    header << "// generator's kComponentsNotFieldEditable set and minus every field the\n";
    header << "// shared field scan drops (non-public, OLO_SERIALIZE(Skip), or a type with\n";
    header << "// no PinType: u64 / ivec / quat / mat / Ref<T> / container).\n";
    header << "//\n";
    header << "// This is the ENGINE sibling of McpFieldRegistry.Generated.inl — same scan,\n";
    header << "// same exclusions, same bounds — because a graph runs in OloRuntime and\n";
    header << "// OloServer, which do not link the editor.\n";
    header << "//\n";
    header << "// A ranged entry (OLO_VSF_FIELD_RANGE) carries the SAME bounds the scene\n";
    header << "// serializer enforces on load — from the field's OLO_SERIALIZE(Clamp, ...)\n";
    header << "// annotation, or (for a component the serializer keeps hand-written) from\n";
    header << "// the generator's kHandWrittenFieldClamps table. A graph write outside the\n";
    header << "// range is CLAMPED, so a graph cannot put a component into a state a scene\n";
    header << "// load could never produce.\n";
    header << "//\n";
    header << "// #include'd at anonymous-namespace scope in ComponentFieldRegistry.cpp,\n";
    header << "// where the OLO_VSF_* macros are in scope. Entries are split across\n";
    header << "// BuildRegistryChunkN functions (driver: BuildRegistryChunks) so no single\n";
    header << "// function is large enough to run clang-cl Release+ASan out of memory —\n";
    header << "// see ChunkWriter in tools/OloHeaderTool/main.cpp.\n\n";

    std::size_t emitted = 0;
    for (auto const& [name, info] : comps)
    {
        if (kComponentsNotFieldEditable.contains(name))
            continue;

        std::ostringstream body;
        std::size_t before = emitted;
        EmitVisualScriptFieldsRecursive(body, name, info.fields, "", "", 0, emitted);
        if (emitted == before)
            continue; // no PinType-shaped leaf anywhere in this component

        writer.AddBlock("// " + name + "\n" + body.str() + "\n", emitted - before);
    }
    return emitted;
}

static void EmitVisualScriptFieldsRecursive(std::ostream& out, const std::string& component,
                                            const std::vector<SerField>& fields,
                                            const std::string& keyPrefix, const std::string& memberPrefix,
                                            int depth, std::size_t& emitted)
{
    for (const SerField& f : fields)
    {
        if (f.isVector || f.isSet || f.isMap)
            continue;

        // A nested record — trivial or PARTIAL — is descended into exactly as the
        // MCP emitter descends it, so a graph addresses component
        // "ParticleSystemComponent" field "System.Emitter.RateOverTime" with the
        // same dotted key an agent uses over MCP. One classification, two
        // consumers.
        if (f.type == PropType::Struct)
        {
            if (depth + 1 >= kFieldMaxNestingDepth)
                continue;
            EmitVisualScriptFieldsRecursive(out, component, f.subFields, keyPrefix + f.key + ".",
                                            memberPrefix + f.member + ".", depth + 1, emitted);
            continue;
        }

        const std::optional<std::string> pin = VisualScriptPinType(f);
        if (!pin)
            continue;

        const std::string key = keyPrefix + f.key;
        if (kFieldsNotLiveEditable.contains(component + "." + key))
            continue;

        FieldRange range;
        // Reject shares Clamp's bounds here, for the same reason the MCP emitter
        // gives: this registry can range a write but not refuse one, and a value
        // bounded to something the loader accepts beats one it would silently
        // discard on the next scene load.
        if ((f.hasClamp || f.hasReject) && IsRangeableField(f))
            range = FieldRange{ f.clampMin, f.clampMax };
        if (auto it = kHandWrittenFieldClamps.find(component + "." + key);
            it != kHandWrittenFieldClamps.end() && IsRangeableField(f))
            range = it->second;

        if (range.min || range.max)
        {
            out << "registry.push_back(OLO_VSF_FIELD_RANGE(" << component << ", \"" << key << "\", "
                << memberPrefix << f.member << ", " << *pin << ", "
                << VisualScriptBound(range.min) << ", " << VisualScriptBound(range.max) << "));\n";
        }
        else
        {
            out << "registry.push_back(OLO_VSF_FIELD(" << component << ", \"" << key << "\", "
                << memberPrefix << f.member << ", " << *pin << "));\n";
        }
        ++emitted;
    }
}

// Writes <vs_out_dir>/ComponentFieldRegistry.Generated.inl, #include'd by
// OloEngine/src/OloEngine/Scripting/VisualScript/ComponentFieldRegistry.cpp.
static bool WriteVisualScriptFieldRegistry(const fs::path& visualScriptOutDir,
                                           const std::map<std::string, ComponentSerInfo>& componentFields)
{
    std::ostringstream ss;
    ChunkWriter writer(ss, "ComponentFieldEntry");
    const std::size_t emitted = EmitVisualScriptFieldRegistry(writer, ss, componentFields);
    writer.Finish();

    // Same non-empty guard the tuple and save-game writers use, and for the same
    // reason: an empty registry is not a legitimate outcome of a healthy scan, and
    // silently shipping one would make every Get/Set Field node in every graph
    // report "unknown field" at runtime with nothing in the build to say why.
    if (emitted == 0)
    {
        std::cerr << "ERROR: No visual-script component fields collected — refusing to overwrite "
                     "ComponentFieldRegistry.Generated.inl with an empty registry.\n";
        return false;
    }
    std::cout << "OloHeaderTool: Visual-script field registry — " << emitted << " fields ("
              << kComponentsNotFieldEditable.size() << " runtime-only components excluded)\n";
    return ReportWrite(visualScriptOutDir / "ComponentFieldRegistry.Generated.inl", ss.str());
}

// ════════════════════════════════════════════════════════════════════════════
// Module mode (issue #1731, ADR 0027 §4)
//
// A project's native game module is a second scan root with an output root of its
// own. Nothing above this banner is told about it: engine mode never walks the
// module tree and module mode never writes an engine artefact, so no game type can
// reach the AllComponents tuple, the engine's generated serializer blocks, the MCP
// and visual-script registries or OloEngine-ScriptCore.
//
// What it writes, from every `struct *Component` under the module root:
//   GameModuleComponents.Generated.cpp (C++ output root) — a whole translation unit
//       defining OloEngine::RegisterGeneratedGameComponents, which
//       Project/GameModule/GameModule.h declares: one GameComponentInfo per
//       component with its scene-YAML serializer pair and inspector field table,
//       plus one read-only C# accessor per OLO_PROPERTY;
//   Components.Generated.cs (C# output root) — the managed classes, getter-only;
//   InternalCalls.Generated.cs (C# output root) — their internal-call declarations.
//
// The engine tree is read for TYPE CONTEXT only (an engine enum or nested struct
// that a module component uses as a member): both trees are classified together and
// only what the module root defines is kept.
//
// The two modes differ in policy in exactly one place. Engine mode leaves a
// component it cannot serialize to the hand-written blocks in SceneSerializer.cpp.
// Module mode has no hand-written fallback and no exclusion set, so it REFUSES such
// a component and names the member: a game component nobody serializes is silent
// scene-data loss, and the author is the only one who can say whether the member is
// authored data (change its type) or runtime state (OLO_SERIALIZE(Skip)).
// ════════════════════════════════════════════════════════════════════════════

struct ModuleOptions
{
    std::string moduleName;
    std::string moduleNamespace;
    fs::path engineScanRoot;
    fs::path moduleScanRoot;
    fs::path cppOutputRoot;
    fs::path csOutputRoot;
    fs::path depfilePath;
    fs::path stampPath;
};

// One `*Component` definition under the module scan root, and where it sits.
struct ModuleTypeSite
{
    std::string name;
    std::string includePath;             // its header, relative to the module scan root, forward slashes
    std::string enclosingNamespace;      // "A::B"; empty at global scope
    bool isClass = false;                // declared with `class`
    bool insideRecordOrFunction = false; // nested in another type or in a function body
    bool hasBaseClass = false;           // a base-clause follows the name
    bool insideConditional = false;      // inside an #if/#ifdef/#ifndef block (an include guard excepted)
};

// Everything the emitters need for one accepted module component.
struct ModuleTypeModel
{
    std::string name;
    std::string qualifiedName; // "::Kestrel::KestrelProbeComponent"
    std::string includePath;
    std::vector<SerField> fields;        // the serialized members, in declaration order
    std::vector<PropertyDef> properties; // one read-only C# accessor each, in declaration order
};

// A C# reserved keyword cannot name a generated property (`public float event`
// does not compile). Contextual keywords (`value`, `var`, ...) are valid there.
static bool IsCSharpKeyword(std::string_view s)
{
    static const std::set<std::string_view> kKeywords = {
        "abstract", "as", "base", "bool", "break", "byte", "case", "catch", "char", "checked", "class", "const",
        "continue", "decimal", "default", "delegate", "do", "double", "else", "enum", "event", "explicit", "extern",
        "false", "finally", "fixed", "float", "for", "foreach", "goto", "if", "implicit", "in", "int", "interface",
        "internal", "is", "lock", "long", "namespace", "new", "null", "object", "operator", "out", "override",
        "params", "private", "protected", "public", "readonly", "ref", "return", "sbyte", "sealed", "short", "sizeof",
        "stackalloc", "static", "string", "struct", "switch", "this", "throw", "true", "try", "typeof", "uint",
        "ulong", "unchecked", "unsafe", "ushort", "using", "virtual", "void", "volatile", "while"
    };
    return kKeywords.contains(s);
}

static bool IsPlainIdentifier(std::string_view s)
{
    if (s.empty() || !(std::isalpha(static_cast<unsigned char>(s[0])) || s[0] == '_'))
        return false;
    return std::ranges::all_of(s, [](unsigned char c)
                               { return std::isalnum(c) || c == '_'; });
}

// Record every `*Component` definition in one module header together with the
// scope it is declared in.
//
// Which line defines a component is decided by ComponentDefinitionOnLine, the rule
// engine mode uses. The scope is tracked beside it because the generated file has
// to spell each type (`::Kestrel::KestrelProbeComponent`): a component declared in
// another namespace, or nested inside a type, would otherwise surface as a compile
// error in generated code instead of as a message naming the header.
//
// The tracker is textual, like every scan in this tool: it follows `{` / `}` and
// `namespace <name>` outside comments and string literals and skips preprocessor
// lines. A header whose braces only balance per `#if` branch can therefore be
// misread; the result is a refusal that names the namespace the tool thinks it saw,
// never a silently wrong registration.
//
// Two cases the line scan cannot settle are refused through `errors` rather than
// guessed at: a component defined inside a preprocessor conditional (the scan
// cannot tell whether the build includes that branch, and registering a type the
// compiler never sees breaks the generated source), and a `struct *Component {`
// the line rule did not record (a definition sharing its line with `namespace X {`),
// which would otherwise be left out of the registration without a word.
static void CollectModuleTypeSites(const std::string& source, const std::string& includePath,
                                   std::vector<ModuleTypeSite>& sites, std::vector<std::string>& errors)
{
    const size_t sitesBefore = sites.size();
    // One entry per open #if/#ifdef/#ifndef: true when it counts as a conditional,
    // false for the file's include guard.
    std::vector<bool> conditionals;
    bool sawDirective = false;
    std::string guardCandidate;
    struct Scope
    {
        bool isNamespace = false;
        std::string name;
    };
    std::vector<Scope> scopes;
    bool namespacePending = false; // saw `namespace <name>`, its `{` not yet
    std::string pendingName;
    bool inBlockComment = false;
    // The component whose body has not opened yet: a single ':' before its '{'
    // starts a base-clause.
    std::optional<size_t> siteAwaitingBody;

    auto isWordChar = [](char c)
    { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };

    std::istringstream stream(source);
    std::string line;
    while (std::getline(stream, line))
    {
        const std::string trimmed = Trim(StripBlockComments(Trim(line), inBlockComment));

        if (trimmed.starts_with('#'))
        {
            // Directive name and first argument: "#  ifndef FOO" -> ("ifndef", "FOO").
            std::istringstream directive(trimmed.substr(1));
            std::string word;
            std::string argument;
            directive >> word >> argument;
            const bool first = !sawDirective;
            sawDirective = true;
            if (word == "if" || word == "ifdef" || word == "ifndef")
            {
                conditionals.push_back(true);
                guardCandidate = (first && word == "ifndef") ? argument : std::string{};
            }
            else if (word == "define" && !guardCandidate.empty() && argument == guardCandidate && conditionals.size() == 1)
            {
                conditionals.back() = false; // `#ifndef X` / `#define X`: the include guard
                guardCandidate.clear();
            }
            else if (word == "endif" && !conditionals.empty())
            {
                conditionals.pop_back();
            }
            else
            {
                guardCandidate.clear();
            }
            continue; // a preprocessor line opens no scope
        }

        // Recorded BEFORE this line's braces are counted, so the scope stack is the
        // one the definition is declared in, not the one its own body opens.
        if (std::string name = ComponentDefinitionOnLine(trimmed); !name.empty())
        {
            ModuleTypeSite site;
            site.name = std::move(name);
            site.includePath = includePath;
            site.isClass = trimmed.starts_with("class ");
            site.insideConditional = std::ranges::any_of(conditionals, [](bool counts)
                                                         { return counts; });
            for (auto const& scope : scopes)
            {
                if (!scope.isNamespace)
                {
                    site.insideRecordOrFunction = true;
                    continue;
                }
                if (scope.name.empty())
                    continue; // an unnamed namespace adds nothing to the qualified name
                if (!site.enclosingNamespace.empty())
                    site.enclosingNamespace += "::";
                site.enclosingNamespace += scope.name;
            }
            sites.push_back(std::move(site));
            siteAwaitingBody = sites.size() - 1;
        }

        for (size_t i = 0; i < trimmed.size();)
        {
            const char c = trimmed[i];
            if (c == '/' && i + 1 < trimmed.size() && trimmed[i + 1] == '/')
                break; // the rest of the line is a comment
            if (c == '"' || (c == '\'' && !(i > 0 && isWordChar(trimmed[i - 1]))))
            {
                // A string or character literal: skip to its closing quote. A quote
                // right after a word character is a digit separator (1'000), not a
                // literal.
                const char quote = c;
                ++i;
                while (i < trimmed.size() && trimmed[i] != quote)
                    i += (trimmed[i] == '\\') ? 2 : 1;
                ++i;
                continue;
            }
            if (std::isalpha(static_cast<unsigned char>(c)) || c == '_')
            {
                const size_t wordStart = i;
                while (i < trimmed.size() && isWordChar(trimmed[i]))
                    ++i;
                if (trimmed.compare(wordStart, i - wordStart, "namespace") == 0)
                {
                    while (i < trimmed.size() && (trimmed[i] == ' ' || trimmed[i] == '\t'))
                        ++i;
                    const size_t nameStart = i;
                    while (i < trimmed.size() && (isWordChar(trimmed[i]) || trimmed[i] == ':'))
                        ++i;
                    pendingName = trimmed.substr(nameStart, i - nameStart);
                    namespacePending = true;
                }
                continue;
            }
            if (c == '{')
            {
                scopes.push_back({ namespacePending, namespacePending ? pendingName : std::string{} });
                namespacePending = false;
                pendingName.clear();
                siteAwaitingBody.reset();
            }
            else if (c == '}')
            {
                if (!scopes.empty())
                    scopes.pop_back();
            }
            else if (c == ';' || c == '=')
            {
                // `using namespace X;` and `namespace A = B;` open no scope.
                namespacePending = false;
                pendingName.clear();
            }
            else if (c == ':')
            {
                if (i + 1 < trimmed.size() && trimmed[i + 1] == ':')
                    ++i; // a scope operator, both characters
                else if (siteAwaitingBody)
                    sites[*siteAwaitingBody].hasBaseClass = true;
                else
                {
                    // A label, a bitfield or a constructor initializer: no scope.
                }
            }
            else
            {
                // No additional handling required.
            }
            ++i;
        }
    }

    // Every `struct|class <Name>Component ... {` in the file, comments stripped, must
    // have been recorded above. One the line rule missed would be classified but
    // never registered, so the module would build without it.
    std::string code;
    {
        bool inComment = false;
        std::istringstream lines(source);
        while (std::getline(lines, line))
        {
            std::string text = StripBlockComments(line, inComment);
            if (const size_t slash = text.find("//"); slash != std::string::npos)
                text.erase(slash);
            if (!Trim(text).starts_with('#'))
                code += text + '\n';
        }
    }
    static const std::regex kDefinition(
        R"(\b(?:struct|class)\s+(?:alignas\s*\([^)]*\)\s*|\[\[[^\]]*\]\]\s*)*([A-Za-z_]\w*Component)\s*(?:final\s*)?(?::[^{;]*)?\{)");
    for (std::sregex_iterator it(code.begin(), code.end(), kDefinition), end; it != end; ++it)
    {
        const std::string name = (*it)[1].str();
        const bool recorded = std::any_of(sites.begin() + static_cast<std::ptrdiff_t>(sitesBefore), sites.end(),
                                          [&name](const ModuleTypeSite& site)
                                          { return site.name == name; });
        if (!recorded)
        {
            errors.push_back(std::format("module component '{}' ({}) is defined on a line the scan does not read as a "
                                         "component definition (for example on the same line as its `namespace`); "
                                         "start `struct {}` on a line of its own",
                                         name, includePath, name));
        }
    }
}

// The path of every Ref<T> member reachable through `fields`, as the author would
// write it ("Material", "Slots[].Texture").
static void CollectRefMembers(const std::vector<SerField>& fields, const std::string& prefix,
                              std::vector<std::string>& paths)
{
    for (auto const& f : fields)
    {
        const std::string path = prefix + f.member;
        if (f.type == PropType::Ref)
            paths.push_back(path);
        else if (f.type == PropType::Struct)
            CollectRefMembers(f.subFields, path + (f.isVector ? "[]." : "."), paths);
        else
        {
            // No other shape can hold a Ref<T>: the classifier rejects a container of one.
        }
    }
}

// Inspector title for a component: the type name without its `Component` suffix,
// split at CamelCase boundaries ("KestrelProbeComponent" -> "Kestrel Probe",
// "UIButtonComponent" -> "UI Button").
static std::string ModuleDisplayName(const std::string& typeName)
{
    constexpr std::string_view kSuffix = "Component";
    std::string_view base = typeName;
    if (base.size() > kSuffix.size() && base.ends_with(kSuffix))
        base.remove_suffix(kSuffix.size());

    std::string display;
    for (size_t i = 0; i < base.size(); ++i)
    {
        const auto c = static_cast<unsigned char>(base[i]);
        if (i > 0 && std::isupper(c))
        {
            const auto prev = static_cast<unsigned char>(base[i - 1]);
            const bool nextIsLower = i + 1 < base.size() && std::islower(static_cast<unsigned char>(base[i + 1]));
            if (std::islower(prev) || (std::isupper(prev) && nextIsLower))
                display += ' ';
        }
        display += base[i];
    }
    return display;
}

// The GameFieldType enumerator (Project/GameModule/GameComponentInfo.h) the generic
// inspector draws a member of this type with, or nullptr for one it cannot draw:
// small ints, enums, integer vectors, quaternions, matrices, FString, nested
// structs and Ref<T>. Such a member still round-trips through scene YAML; it is
// listed as GameFieldType::Unsupported so the inspector can say so.
static const char* ModuleFieldTypeName(PropType t)
{
    switch (t)
    {
        case PropType::Float:
            return "Float";
        case PropType::Bool:
            return "Bool";
        case PropType::Int:
            return "Int";
        case PropType::UInt:
            return "UInt";
        case PropType::U64:
        case PropType::AssetHandle:
            return "U64";
        case PropType::Vec2:
            return "Vec2";
        case PropType::Vec3:
            return "Vec3";
        case PropType::Vec4:
            return "Vec4";
        case PropType::String:
            return "String";
        default:
            return nullptr;
    }
}

// One GameFieldInfo, filled member by member so the generated code does not depend
// on the struct's member order. `fieldType` is nullptr for an Unsupported field,
// which leaves Access null as GameFieldInfo documents. The bounds are C++
// expressions exactly as written in OLO_SERIALIZE(Clamp / Reject, Min=…, Max=…);
// the annotation takes one number per bound, also on a glm::vec3 / vec4 member
// (where the loader broadcasts it), which is what the f64 here carries.
static void EmitModuleFieldEntry(std::ostream& out, const std::string& indent, const std::string& qualifiedType,
                                 const std::string& key, const std::string& member, const char* fieldType,
                                 bool readOnly, const std::optional<std::string>& minExpr,
                                 const std::optional<std::string>& maxExpr)
{
    out << indent << "{\n";
    out << indent << "    GameFieldInfo field;\n";
    out << indent << "    field.Name = \"" << key << "\";\n";
    out << indent << "    field.Type = GameFieldType::" << (fieldType ? fieldType : "Unsupported") << ";\n";
    if (fieldType)
    {
        out << indent << "    field.Access = [](void* component) -> void*\n";
        out << indent << "    { return &static_cast<" << qualifiedType << "*>(component)->" << member << "; };\n";
    }
    out << indent << "    field.ReadOnly = " << (readOnly ? "true" : "false") << ";\n";
    if (minExpr)
    {
        out << indent << "    field.HasMin = true;\n";
        out << indent << "    field.Min = static_cast<f64>(" << *minExpr << ");\n";
    }
    if (maxExpr)
    {
        out << indent << "    field.HasMax = true;\n";
        out << indent << "    field.Max = static_cast<f64>(" << *maxExpr << ");\n";
    }
    out << indent << "    info.Fields.push_back(std::move(field));\n";
    out << indent << "}\n";
}

// The inspector field table of one component: every serialized member, editable,
// then every OLO_PROPERTY member that is NOT serialized (an OLO_SERIALIZE(Skip)
// runtime field), read-only, so Play is observable without being editable.
static void EmitModuleFieldTable(std::ostream& out, const std::string& indent, const ModuleTypeModel& type)
{
    std::set<std::string> listed;
    for (auto const& f : type.fields)
    {
        listed.insert(f.member);
        const bool container = f.isVector || f.isSet || f.isMap;
        const char* fieldType = container ? nullptr : ModuleFieldTypeName(f.type);
        const bool bounded = fieldType != nullptr && (f.hasClamp || f.hasReject);
        EmitModuleFieldEntry(out, indent, type.qualifiedName, f.key, f.member, fieldType, false,
                             bounded ? f.clampMin : std::nullopt, bounded ? f.clampMax : std::nullopt);
    }
    for (auto const& prop : type.properties)
    {
        // A custom Get has no member to address, and a Type override means the
        // member is not the type the property claims (an enum exposed as int), so
        // neither can be read through a typed pointer to the member.
        if (!prop.customGet.empty() || prop.typeOverridden)
            continue;
        const char* fieldType = ModuleFieldTypeName(prop.type);
        if (fieldType == nullptr || !listed.insert(prop.cppField).second)
            continue;
        EmitModuleFieldEntry(out, indent, type.qualifiedName, StripPrefix(prop.cppField, "m_"), prop.cppField,
                             fieldType, true, std::nullopt, std::nullopt);
    }
}

// The native function behind one accessor ("KestrelProbeComponent_GetRate"). The C#
// declaration, the native definition and the name Mono resolves the internal call
// by ("Kestrel.InternalCalls::KestrelProbeComponent_GetRate") are all built from
// this, so they agree.
static std::string ModuleGetterName(const ModuleTypeModel& type, const PropertyDef& prop)
{
    return type.name + "_Get" + prop.scriptName;
}

static void EmitModuleRegistrationCpp(std::ostream& out, const ModuleOptions& opts,
                                      const std::vector<ModuleTypeModel>& types)
{
    const std::string& ns = opts.moduleNamespace;

    out << "// Auto-generated by OloHeaderTool (module mode) — DO NOT EDIT MANUALLY\n";
    out << "// Re-generate with: cmake --build <build dir> --target " << opts.moduleName << "-GenerateBindings\n";
    out << "//\n";
    out << "// The generated registration of the native game module '" << opts.moduleName << "' (issue #1731):\n";
    out << "// for every `struct *Component` under the module's source root, its component\n";
    out << "// record, its scene-YAML serializer pair, its inspector field table and one\n";
    out << "// read-only C# accessor per OLO_PROPERTY. The module's RegisterGameModule calls\n";
    out << "// RegisterGeneratedGameComponents; nothing in the engine names these types.\n";
    out << "//\n";
    out << "// A component is generated only when every member that is not\n";
    out << "// OLO_SERIALIZE(Skip) is serializer-trivial; the tool refuses any other, so\n";
    out << "// there is no hand-written serializer to keep in step with this file.\n\n";

    // First, as in every engine translation unit: on Windows the engine's headers
    // only parse in the order the precompiled header establishes (<windows.h>
    // defines Yield, which FPlatformProcess::Yield otherwise collides with). A no-op
    // when the module target force-includes a precompiled header of its own.
    out << "#include \"OloEnginePCH.h\"\n\n";
    out << "#include \"OloEngine/Core/Base.h\"\n";
    out << "#include \"OloEngine/Core/UUID.h\"\n";
    out << "#include \"OloEngine/Core/YAMLConverters.h\"\n";
    out << "#include \"OloEngine/Asset/AssetManager.h\"\n";
    out << "#include \"OloEngine/Project/GameModule/GameModule.h\"\n";
    out << "#include \"OloEngine/Scene/Entity.h\"\n";
    out << "#include \"OloEngine/Scene/Scene.h\"\n";
    out << "#include \"OloEngine/Scripting/C#/ScriptEngine.h\"\n\n";
    out << "#include <yaml-cpp/yaml.h>\n\n";
    out << "#include <algorithm>\n";
    out << "#include <cmath>\n";
    out << "#include <string>\n";
    out << "#include <utility>\n";
    out << "#include <vector>\n";

    std::set<std::string> includes;
    for (auto const& type : types)
        includes.insert(type.includePath);
    if (!includes.empty())
    {
        out << "\n// Every module header that defines a component, relative to the module's source\n";
        out << "// root, which the module target has on its include path.\n";
        for (auto const& include : includes)
            out << "#include \"" << include << "\"\n";
    }

    out << "\nnamespace OloEngine\n{\n";

    if (!types.empty())
    {
        out << "    // The engine declares these two per component type and defines them only for\n";
        out << "    // its own components; without a definition here AddComponent<T> and\n";
        out << "    // RemoveComponent<T> of a game component do not link.\n";
        for (auto const& type : types)
        {
            out << "    template<>\n";
            out << "    void Scene::OnComponentAdded<" << type.qualifiedName << ">(Entity, " << type.qualifiedName << "&)\n";
            out << "    {\n    }\n";
            out << "    template<>\n";
            out << "    void Scene::OnComponentRemoved<" << type.qualifiedName << ">(Entity, " << type.qualifiedName << "&)\n";
            out << "    {\n    }\n";
        }

        out << "\n    namespace\n    {\n";
        out << "        // The field emitters are shared with the engine's own serializer codegen and\n";
        out << "        // write expressions (Clamp bounds) exactly as the module's headers spell them.\n";
        out << "        using namespace ::" << ns << ";\n";

        const std::string indent = "        ";
        for (auto const& type : types)
        {
            out << "\n";
            out << indent << "// ── " << type.name << " ──\n\n";

            out << indent << "void SerializeYaml_" << type.name << "(YAML::Emitter& out, Entity entity)\n";
            out << indent << "{\n";
            out << indent << "    if (!entity.HasComponent<" << type.qualifiedName << ">())\n";
            out << indent << "        return;\n";
            out << indent << "    out << YAML::Key << \"" << type.name << "\";\n";
            out << indent << "    out << YAML::BeginMap; // " << type.name << "\n";
            if (!type.fields.empty())
            {
                out << indent << "    auto const& comp = entity.GetComponent<" << type.qualifiedName << ">();\n";
                EmitSerializeFields(out, type.fields, "comp", indent + "    ", 0);
            }
            out << indent << "    out << YAML::EndMap; // " << type.name << "\n";
            out << indent << "}\n\n";

            out << indent << "void DeserializeYaml_" << type.name
                << "(const YAML::Node& entity, Entity& deserializedEntity)\n";
            out << indent << "{\n";
            out << indent << "    if (auto node = entity[\"" << type.name << "\"]; node)\n";
            out << indent << "    {\n";
            if (type.fields.empty())
            {
                // Nothing is serialized (every member is runtime state): the key's
                // presence is the whole record.
                out << indent << "        deserializedEntity.AddComponent<" << type.qualifiedName << ">();\n";
            }
            else
            {
                out << indent << "        auto& comp = deserializedEntity.AddComponent<" << type.qualifiedName << ">();\n";
                EmitDeserializeFields(out, type.fields, "comp", "node", indent + "        ", 0);
            }
            out << indent << "    }\n";
            out << indent << "}\n";

            if (!type.properties.empty())
            {
                out << "\n";
                out << indent << "// Read-only C# accessors, one per OLO_PROPERTY. There are no setters: C#\n";
                out << indent << "// never writes a game module's authoritative state, it submits commands.\n";
                for (size_t i = 0; i < type.properties.size(); ++i)
                {
                    std::ostringstream getter;
                    EmitCppGetter(getter, indent, "", ModuleGetterName(type, type.properties[i]), type.qualifiedName,
                                  type.properties[i], /*constComponent=*/true);
                    // The shared emitter ends every definition with a blank line, which
                    // engine mode wants between a getter and its setter; here the last one
                    // is followed by the next component's banner or the namespace's end.
                    std::string text = getter.str();
                    if (i + 1 == type.properties.size() && text.ends_with("\n\n"))
                        text.pop_back();
                    out << text;
                }
            }
        }
        out << "    } // namespace\n\n";
    }

    if (types.empty())
    {
        out << "    // The module defines no `struct *Component`, so there is nothing to register.\n";
        out << "    void RegisterGeneratedGameComponents(GameModuleRegistry&)\n";
        out << "    {\n";
        out << "    }\n";
    }
    else
    {
        out << "    void RegisterGeneratedGameComponents(GameModuleRegistry& registry)\n";
        out << "    {\n";
        const std::string indent = "        ";
        for (auto const& type : types)
        {
            out << indent << "{\n";
            out << indent << "    GameComponentInfo info = MakeGameComponentInfo<" << type.qualifiedName << ">(\"" << type.name
                << "\", \"" << ModuleDisplayName(type.name) << "\");\n";
            out << indent << "    info.ManagedNamespace = \"" << ns << "\";\n";
            out << indent << "    info.SerializeYaml = &SerializeYaml_" << type.name << ";\n";
            out << indent << "    info.DeserializeYaml = &DeserializeYaml_" << type.name << ";\n";
            EmitModuleFieldTable(out, indent + "    ", type);
            out << indent << "    registry.AddComponent(std::move(info));\n";
            out << indent << "}\n";
        }

        bool anyBinding = false;
        for (auto const& type : types)
        {
            for (auto const& prop : type.properties)
            {
                if (!anyBinding)
                    out << "\n";
                anyBinding = true;
                const std::string getter = ModuleGetterName(type, prop);
                out << indent << "registry.AddScriptBinding(\"" << ns << ".InternalCalls::" << getter
                    << "\", reinterpret_cast<const void*>(&" << getter << "));\n";
            }
        }
        out << "    }\n";
    }

    out << "} // namespace OloEngine\n";
}

// The managed classes. Every component gets one, also with no OLO_PROPERTY, so
// Entity.HasComponent<T>() works for all of them. Properties are getter-only, and
// engine types are namespace-qualified rather than imported: with `using OloEngine;`
// the name `InternalCalls` would be ambiguous between the engine's class and the
// module's own.
static void EmitModuleCsComponents(std::ostream& out, const ModuleOptions& opts,
                                   const std::vector<ModuleTypeModel>& types)
{
    out << "// Auto-generated by OloHeaderTool (module mode) — DO NOT EDIT MANUALLY\n";
    out << "//\n";
    out << "// The managed view of the native game module '" << opts.moduleName << "': one class per component,\n";
    out << "// one read-only property per OLO_PROPERTY. Read-only by design: C# never writes a\n";
    out << "// game module's authoritative state, it submits commands (issue #1731).\n\n";
    out << "namespace " << opts.moduleNamespace << "\n{\n";

    for (size_t t = 0; t < types.size(); ++t)
    {
        auto const& type = types[t];
        if (t > 0)
            out << "\n";
        out << "\tpublic partial class " << type.name << " : OloEngine.Component\n";
        out << "\t{\n";
        for (size_t i = 0; i < type.properties.size(); ++i)
        {
            auto const& prop = type.properties[i];
            const std::string getter = ModuleGetterName(type, prop);
            if (i > 0)
                out << "\n";
            if (IsScalar(prop.type) || prop.type == PropType::String)
            {
                out << "\t\tpublic " << CsType(prop.type) << " " << prop.scriptName << " => InternalCalls." << getter
                    << "(Entity.ID);\n";
            }
            else
            {
                const std::string cs = "OloEngine." + CsType(prop.type);
                out << "\t\tpublic " << cs << " " << prop.scriptName << "\n";
                out << "\t\t{\n";
                out << "\t\t\tget\n";
                out << "\t\t\t{\n";
                out << "\t\t\t\tInternalCalls." << getter << "(Entity.ID, out " << cs << " value);\n";
                out << "\t\t\t\treturn value;\n";
                out << "\t\t\t}\n";
                out << "\t\t}\n";
            }
        }
        out << "\t}\n";
    }

    out << "}\n";
}

static void EmitModuleCsInternalCalls(std::ostream& out, const ModuleOptions& opts,
                                      const std::vector<ModuleTypeModel>& types)
{
    out << "// Auto-generated by OloHeaderTool (module mode) — DO NOT EDIT MANUALLY\n";
    out << "//\n";
    out << "// The internal calls behind the read-only component properties of the native game\n";
    out << "// module '" << opts.moduleName << "'. Bound by the module's generated registration.\n\n";
    out << "using System.Runtime.CompilerServices;\n\n";
    out << "namespace " << opts.moduleNamespace << "\n{\n";
    out << "\tinternal static partial class InternalCalls\n";
    out << "\t{\n";

    bool first = true;
    for (auto const& type : types)
    {
        if (type.properties.empty())
            continue;
        if (!first)
            out << "\n";
        first = false;
        out << "\t\t#region " << type.name << "\n";
        for (auto const& prop : type.properties)
        {
            const std::string getter = ModuleGetterName(type, prop);
            out << "\t\t[MethodImpl(MethodImplOptions.InternalCall)]\n";
            if (IsScalar(prop.type) || prop.type == PropType::String)
            {
                out << "\t\tinternal static extern " << CsType(prop.type) << " " << getter << "(ulong entityID);\n";
            }
            else
            {
                out << "\t\tinternal static extern void " << getter << "(ulong entityID, out OloEngine."
                    << CsType(prop.type) << " value);\n";
            }
        }
        out << "\t\t#endregion\n";
    }

    out << "\t}\n}\n";
}

// True when `inner` is `outer` or lies under it. Unresolvable paths compare as
// unrelated; the scan itself then reports what is wrong with them.
static bool IsSameOrInside(const fs::path& inner, const fs::path& outer)
{
    std::error_code ec;
    const fs::path a = fs::weakly_canonical(inner, ec);
    if (ec)
        return false;
    const fs::path b = fs::weakly_canonical(outer, ec);
    if (ec)
        return false;
    const fs::path relative = a.lexically_relative(b);
    return !relative.empty() && *relative.begin() != "..";
}

static void PrintUsage();

// Parse `--option value` pairs into `opts`. Returns false, after printing what is
// wrong, on a positional argument, an unknown or repeated option, a missing value
// or a missing required option.
static bool ParseModuleOptions(int argc, char* argv[], ModuleOptions& opts)
{
    struct OptionSpec
    {
        std::string_view flag;
        bool required;
    };
    static constexpr std::array<OptionSpec, 8> kOptions = { {
        { "--module", true },
        { "--namespace", true },
        { "--engine-scan", true },
        { "--module-scan", true },
        { "--cpp-out", true },
        { "--cs-out", true },
        { "--depfile", false },
        { "--stamp", false },
    } };

    std::map<std::string, std::string, std::less<>> values;
    for (int i = 1; i < argc; ++i)
    {
        const std::string_view arg = argv[i];
        const bool known = std::ranges::any_of(kOptions, [arg](const OptionSpec& option)
                                               { return option.flag == arg; });
        if (!known)
        {
            if (arg.starts_with("--"))
            {
                std::cerr << "ERROR: Unknown option '" << arg << "'\n";
            }
            else
            {
                std::cerr << "ERROR: Unexpected argument '" << arg
                          << "': module mode (--module) takes options only, not engine mode's positional directories\n";
            }
            PrintUsage();
            return false;
        }
        if (i + 1 >= argc || std::string_view(argv[i + 1]).starts_with("--"))
        {
            std::cerr << "ERROR: " << arg << " requires a value\n";
            PrintUsage();
            return false;
        }
        if (!values.emplace(std::string(arg), argv[i + 1]).second)
        {
            std::cerr << "ERROR: " << arg << " was given more than once\n";
            PrintUsage();
            return false;
        }
        ++i;
    }

    bool complete = true;
    for (auto const& option : kOptions)
    {
        if (option.required && !values.contains(option.flag))
        {
            std::cerr << "ERROR: module mode requires " << option.flag << "\n";
            complete = false;
        }
    }
    if (!complete)
    {
        PrintUsage();
        return false;
    }

    auto value = [&values](std::string_view flag) -> std::string
    {
        const auto it = values.find(flag);
        return it == values.end() ? std::string{} : it->second;
    };
    // A trailing separator would leave the root with an empty last element, and the
    // per-header include path is computed relative to it.
    auto root = [&value](std::string_view flag) -> fs::path
    {
        fs::path path = fs::path(value(flag)).lexically_normal();
        if (!path.has_filename() && path.has_parent_path())
            path = path.parent_path();
        return path;
    };

    opts.moduleName = value("--module");
    opts.moduleNamespace = value("--namespace");
    opts.engineScanRoot = root("--engine-scan");
    opts.moduleScanRoot = root("--module-scan");
    opts.cppOutputRoot = value("--cpp-out");
    opts.csOutputRoot = value("--cs-out");
    opts.depfilePath = value("--depfile");
    opts.stampPath = value("--stamp");
    return true;
}

static int RunModuleMode(int argc, char* argv[])
{
    ModuleOptions opts;
    if (!ParseModuleOptions(argc, argv, opts))
        return 1;

    // The module name lands in a comment and names a build target; the namespace is
    // spelled into C++ and C#. Neither is free text.
    const bool moduleNameOk = !opts.moduleName.empty() &&
                              std::ranges::all_of(opts.moduleName, [](unsigned char c)
                                                  { return std::isalnum(c) || c == '_' || c == '-'; });
    if (!moduleNameOk)
    {
        std::cerr << "ERROR: --module '" << opts.moduleName
                  << "' is not a module name (letters, digits, '_' and '-' only)\n";
        return 1;
    }
    if (IsCSharpKeyword(opts.moduleNamespace))
    {
        std::cerr << "ERROR: --namespace '" << opts.moduleNamespace
                  << "' is a C# keyword; the generated C# would declare `namespace " << opts.moduleNamespace
                  << "` and not compile. Choose another namespace.\n";
        return 1;
    }
    if (!IsPlainIdentifier(opts.moduleNamespace))
    {
        std::cerr << "ERROR: --namespace '" << opts.moduleNamespace
                  << "' is not a single identifier. Every module component lives in one C++ namespace, "
                     "which is also the C# namespace of its generated class.\n";
        return 1;
    }
    // Same rule as engine mode: a depfile's one rule target is the stamp.
    if (!opts.depfilePath.empty() && opts.stampPath.empty())
    {
        std::cerr << "ERROR: --depfile requires --stamp (the depfile's rule target)\n";
        return 1;
    }
    for (const fs::path* scanRoot : { &opts.engineScanRoot, &opts.moduleScanRoot })
    {
        std::error_code ec;
        if (!fs::is_directory(*scanRoot, ec))
        {
            std::cerr << "ERROR: Scan directory does not exist: " << *scanRoot << "\n";
            return 1;
        }
    }
    // Overlapping roots would make every module component collide with itself, or
    // hand engine components to the module.
    if (IsSameOrInside(opts.moduleScanRoot, opts.engineScanRoot) ||
        IsSameOrInside(opts.engineScanRoot, opts.moduleScanRoot))
    {
        std::cerr << "ERROR: --module-scan " << opts.moduleScanRoot << " and --engine-scan " << opts.engineScanRoot
                  << " overlap. A game module's sources live outside the engine source tree.\n";
        return 1;
    }
    // The module's output must never land on the engine's generated files: a module
    // InternalCalls.Generated.cs written over ScriptCore's would put game types into
    // the engine assembly and drop the engine's own declarations. Checked on the
    // resolved paths (a symlink into the engine tree counts), before anything is
    // written. ScriptCore sits beside the engine source tree's parent.
    {
        std::error_code ec;
        const fs::path engineRoot = fs::weakly_canonical(opts.engineScanRoot, ec);
        const fs::path scriptCore = engineRoot.parent_path().parent_path() / "OloEngine-ScriptCore";
        const std::pair<const char*, const fs::path*> outputs[] = { { "--cpp-out", &opts.cppOutputRoot },
                                                                    { "--cs-out", &opts.csOutputRoot },
                                                                    { "--depfile", &opts.depfilePath },
                                                                    { "--stamp", &opts.stampPath } };
        for (const auto& [flag, outputRoot] : outputs)
        {
            if (outputRoot->empty())
                continue;
            if (IsSameOrInside(*outputRoot, engineRoot) || IsSameOrInside(*outputRoot, scriptCore))
            {
                std::cerr << "ERROR: " << flag << " " << *outputRoot
                          << " is inside the engine's sources or OloEngine-ScriptCore. A module writes its generated "
                             "files under its own project, never over the engine's.\n";
                return 1;
            }
        }
    }

    std::cout << "OloHeaderTool: module '" << opts.moduleName << "' — scanning " << opts.moduleScanRoot
              << " (type context from " << opts.engineScanRoot << ") ...\n";

    // Walk both trees up front and bail on a filesystem failure BEFORE anything is
    // derived from a partial list, exactly as engine mode does: a truncated walk of
    // the module tree reads as "those components were deleted", and a truncated walk
    // of the engine tree hides a name collision.
    ScannedHeaders(opts.engineScanRoot);
    ScannedHeaders(opts.moduleScanRoot);
    if (g_ScanFailed)
    {
        std::cerr << "ERROR: The scan did not complete; refusing to regenerate from a partial file list.\n";
        return 1;
    }

    auto finish = [&opts](bool failed) -> int
    {
        return FinishBuildGraphOutputs(opts.depfilePath, opts.stampPath, failed,
                                       "the build rule that runs module mode must list these as explicit DEPENDS");
    };

    std::vector<std::string> errors;

    // ── The module's components, and where each one is declared ───────────────
    std::vector<std::string> moduleSources;
    std::vector<ModuleTypeSite> sites;
    for (auto const& headerPath : ScannedHeaders(opts.moduleScanRoot))
    {
        std::ifstream file(headerPath);
        if (!file.is_open())
        {
            errors.push_back("cannot read module header " + headerPath.generic_string());
            continue;
        }
        moduleSources.emplace_back(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        CollectModuleTypeSites(moduleSources.back(),
                               headerPath.lexically_relative(opts.moduleScanRoot).generic_string(), sites, errors);
    }
    std::ranges::sort(sites, [](const ModuleTypeSite& a, const ModuleTypeSite& b)
                      { return a.name != b.name ? a.name < b.name : a.includePath < b.includePath; });

    // ── The engine's component names (collision check) and header texts ───────
    const std::set<std::string> engineComponents = CollectComponentStructs(opts.engineScanRoot);
    if (engineComponents.empty())
    {
        // Not a legitimately component-free engine: a wrong --engine-scan would make
        // the collision check and the type context silently vacuous.
        errors.push_back("no `struct *Component` definitions found under --engine-scan " +
                         opts.engineScanRoot.generic_string() + " — is it the engine source root?");
    }
    std::vector<std::string> engineSources;
    for (auto const& headerPath : ScannedHeaders(opts.engineScanRoot))
    {
        std::ifstream file(headerPath);
        if (file.is_open())
            engineSources.emplace_back(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }

    // Module headers FIRST. The classifier resolves a member's struct type by leaf
    // name, first definition wins. A name with two different definitions (a module
    // struct that shares its name with an engine struct, say) is refused for any
    // member that uses it, since the scan cannot know which one C++ lookup picks;
    // the error asks for a rename.
    std::vector<std::string_view> classifierSources;
    classifierSources.reserve(moduleSources.size() + engineSources.size());
    for (auto const& source : moduleSources)
        classifierSources.emplace_back(source);
    for (auto const& source : engineSources)
        classifierSources.emplace_back(source);
    const auto classified = OloHeaderTool::ClassifyComponents(classifierSources);

    // ── OLO_PROPERTY: the read-only C# surface ────────────────────────────────
    std::vector<std::string> unmappedProperties;
    const std::vector<ComponentDef> propertyDefs = ParseHeaders(opts.moduleScanRoot, &unmappedProperties);
    for (auto const& unmapped : unmappedProperties)
    {
        std::cerr << "WARNING: OLO_PROPERTY on " << unmapped
                  << " is ignored: its type maps to no C# type and it has no Type override\n";
    }
    std::set<std::string> moduleComponentNames;
    for (auto const& site : sites)
        moduleComponentNames.insert(site.name);
    for (auto const& def : propertyDefs)
    {
        if (!moduleComponentNames.contains(def.name))
        {
            std::cerr << "WARNING: OLO_PROPERTY in " << def.name << " (" << def.sourceFile
                      << ") is ignored: it is not a `struct *Component`\n";
        }
    }

    // ── Accept or refuse each component ───────────────────────────────────────
    const std::string fixHint = " Module mode has no hand-written serializer fallback: change the member's type to a "
                                "serializer-trivial one, or annotate it OLO_SERIALIZE(Skip) if it is runtime state.";
    std::vector<ModuleTypeModel> types;
    for (size_t i = 0; i < sites.size(); ++i)
    {
        auto const& site = sites[i];
        const std::string where = "module component '" + site.name + "' (" + site.includePath + ")";

        if (i > 0 && sites[i - 1].name == site.name)
        {
            errors.push_back(where + " is also defined in " + sites[i - 1].includePath +
                             ": a component name is a scene-YAML key and must be unique in the module");
            continue;
        }

        const size_t errorsBefore = errors.size();
        if (engineComponents.contains(site.name))
        {
            errors.push_back(where + " has the same name as an engine component: the two would share a scene-YAML "
                                     "key and a save-game hash. Rename the module component.");
        }
        if (site.isClass)
            errors.push_back(where + " is declared with `class`; an ECS component is a `struct`");
        if (site.insideConditional)
        {
            errors.push_back(where + " is defined inside an #if/#ifdef/#ifndef block. Module mode cannot tell whether "
                                     "the build includes that branch, and registering a type the compiler never sees "
                                     "breaks the generated source: define the component unconditionally.");
        }
        if (site.hasBaseClass)
        {
            // The field scan reads the struct's own body only (in both modes), so an
            // inherited member would be left out of the scene file without a word.
            errors.push_back(where + " has a base class. The generated serializer covers only the members the "
                                     "struct declares itself, so inherited ones would be silently left out of the "
                                     "scene: declare the members in the component.");
        }
        if (site.insideRecordOrFunction)
        {
            errors.push_back(where + " is declared inside another type or a function body; declare it directly in "
                                     "namespace " +
                             opts.moduleNamespace);
        }
        else if (site.enclosingNamespace != opts.moduleNamespace)
        {
            errors.push_back(where + " is declared in " +
                             (site.enclosingNamespace.empty() ? std::string("the global namespace")
                                                              : "namespace " + site.enclosingNamespace) +
                             ", but every component of this module must be declared in namespace " +
                             opts.moduleNamespace + " (--namespace)");
        }
        else
        {
            // Declared where the generated file will look for it.
        }

        const auto classifiedIt = classified.find(site.name);
        if (classifiedIt == classified.end())
        {
            if (!site.isClass)
            {
                errors.push_back(where + " could not be parsed: write it as `struct " + site.name +
                                 "` followed by a brace-balanced body");
            }
            continue;
        }
        const ComponentSerInfo& info = classifiedIt->second;

        // No member serialized and none rejected leaves two cases. A component whose
        // every member is OLO_SERIALIZE(Skip) is runtime state only: valid, and its
        // presence round-trips as an empty map. A struct with no data member at all
        // cannot be registered today: EnTT stores no instance for an empty type, so
        // registry.emplace<T> / get<T> return nothing, and Entity::AddComponent<T>,
        // GetComponent<T> and MakeGameComponentInfo<T> (which hand out a T&) do not
        // compile for one. Refused here rather than as a template error three
        // headers deep in generated code. If Scene/Entity.h and
        // Project/GameModule/GameComponentInfo.h learn to carry empty types, delete
        // this check: the emitters below already produce the empty-map pair for it.
        if (info.fields.empty() && info.rejected.empty() && info.skippedMembers == 0)
        {
            errors.push_back(where + " declares no data member. EnTT stores no instance for an empty type, so the "
                                     "engine's Entity::AddComponent<T> / GetComponent<T> cannot return a reference to "
                                     "one and it cannot be registered. Give it a member; for a pure tag, "
                                     "`OLO_SERIALIZE(Skip) u8 Tag = 0;`.");
        }
        for (auto const& rejected : info.rejected)
        {
            errors.push_back(std::format("{}: member `{}` cannot be serialized ({}).{}", where, rejected.declaration,
                                         rejected.reason, fixHint));
        }
        // Members the field scan steps over without a word. Engine mode generates
        // the component anyway and leaves them out of its scene block; here that
        // would be the silent loss this mode exists to refuse.
        for (auto const& unscanned : info.unscanned)
        {
            errors.push_back(std::format("{}: member `{}` would be left out of the scene without a word ({}).{}", where,
                                         unscanned.declaration, unscanned.reason, fixHint));
        }
        // Reading a Ref<T> back goes through RestoreSceneAssetReference, which exists
        // only inside SceneSerializer.cpp's translation unit (it records failed
        // resolutions with the scene loader). The module's file cannot call it.
        std::vector<std::string> refMembers;
        CollectRefMembers(info.fields, "", refMembers);
        for (auto const& refMember : refMembers)
        {
            errors.push_back(std::format("{}: member `{}` is a Ref<T>, which module mode cannot deserialize (the "
                                         "engine's asset-reference restore is private to SceneSerializer.cpp). Store an "
                                         "AssetHandle and resolve it at runtime, or annotate the member "
                                         "OLO_SERIALIZE(Skip).",
                                         where, refMember));
        }

        ModuleTypeModel type;
        type.name = site.name;
        type.qualifiedName = "::" + opts.moduleNamespace + "::" + site.name;
        type.includePath = site.includePath;
        type.fields = info.fields;
        for (auto const& def : propertyDefs)
        {
            if (def.name != site.name)
                continue;
            std::set<std::string> scriptNames;
            for (auto const& prop : def.properties)
            {
                if (prop.mcpOnly)
                {
                    std::cerr << "WARNING: OLO_PROPERTY(MCPOnly) on " << site.name << "::" << prop.cppField
                              << " is ignored: a game module has no MCP setter registry\n";
                    continue;
                }
                if (!IsPlainIdentifier(prop.scriptName))
                {
                    errors.push_back(where + ": OLO_PROPERTY name '" + prop.scriptName + "' on member `" +
                                     prop.cppField + "` is not an identifier");
                    continue;
                }
                // Names the generated getter body uses: `Entity` (the base Component's
                // property, read as `Entity.ID`), `InternalCalls` (the class holding
                // the native calls) and `OloEngine` (the namespace of Vector2/3/4). A
                // property with one of them hides it inside the class, and a member
                // named like its class does not compile either.
                if (prop.scriptName == "Entity" || prop.scriptName == "InternalCalls" || prop.scriptName == "OloEngine" ||
                    prop.scriptName == site.name)
                {
                    errors.push_back(std::format("{}: OLO_PROPERTY name '{}' on member `{}` would hide {} in the generated C#; "
                                                 "give it another Name",
                                                 where, prop.scriptName, prop.cppField,
                                                 prop.scriptName == site.name ? std::string("the class's own name")
                                                                              : "'" + prop.scriptName + "', which the getters use"));
                    continue;
                }
                if (IsCSharpKeyword(prop.scriptName))
                {
                    errors.push_back(where + ": OLO_PROPERTY name '" + prop.scriptName + "' on member `" +
                                     prop.cppField + "` is a C# keyword and cannot name the generated property; "
                                                     "give it another Name");
                    continue;
                }
                if (!scriptNames.insert(prop.scriptName).second)
                {
                    errors.push_back(where + ": two OLO_PROPERTY entries are both named '" + prop.scriptName + "'");
                    continue;
                }
                // A custom `Set=` expression is dropped on purpose: module mode
                // emits no setter for it to belong to.
                type.properties.push_back(prop);
            }
        }

        // Two members that map to one YAML key (`int Rate;` and `float m_Rate;`) would
        // be written twice and read back from the same node: refused, in every map.
        const std::function<void(const std::vector<SerField>&, const std::string&)> checkKeys =
            [&](const std::vector<SerField>& fields, const std::string& path)
        {
            std::map<std::string, std::string> owners;
            for (auto const& field : fields)
            {
                if (auto [it, inserted] = owners.emplace(field.key, field.member); !inserted)
                {
                    errors.push_back(std::format("{}: members `{}{}` and `{}{}` are both saved under the scene-file key "
                                                 "'{}'; rename one",
                                                 where, path, it->second, path, field.member, field.key));
                }
                if (field.type == PropType::Struct && !field.subFields.empty())
                    checkKeys(field.subFields, path + field.member + (field.isVector ? "[]." : "."));
            }
        };
        checkKeys(type.fields, "");

        if (errors.size() == errorsBefore)
            types.push_back(std::move(type));
    }

    // Every accessor's native name must be unique across the module: the C#
    // declaration, the native function and the internal-call name are all this
    // one string, so two components whose names concatenate alike would share it.
    {
        std::map<std::string, std::string> getterOwners;
        for (auto const& type : types)
        {
            for (auto const& prop : type.properties)
            {
                const std::string getter = ModuleGetterName(type, prop);
                const std::string owner = type.name + "." + prop.scriptName;
                if (auto [it, inserted] = getterOwners.emplace(getter, owner); !inserted)
                {
                    errors.push_back(std::format("OLO_PROPERTY {} and {} both generate the accessor '{}'; rename one of "
                                                 "the properties",
                                                 it->second, owner, getter));
                }
            }
        }
    }

    if (!errors.empty())
    {
        for (auto const& error : errors)
            std::cerr << "ERROR: " << error << "\n";
        std::cerr << "ERROR: module '" << opts.moduleName << "': " << errors.size()
                  << " error(s); nothing was written.\n";
        return finish(true);
    }

    std::size_t propertyCount = 0;
    for (auto const& type : types)
        propertyCount += type.properties.size();
    std::cout << "OloHeaderTool: module '" << opts.moduleName << "' — " << types.size() << " components, "
              << propertyCount << " read-only C# properties\n";

    // Generate everything before writing anything, so a failure cannot leave the
    // three files describing different component sets.
    std::ostringstream registration;
    EmitModuleRegistrationCpp(registration, opts, types);
    std::ostringstream csComponents;
    EmitModuleCsComponents(csComponents, opts, types);
    std::ostringstream csInternalCalls;
    EmitModuleCsInternalCalls(csInternalCalls, opts, types);

    bool writeFailed = false;
    if (!ReportWrite(opts.cppOutputRoot / "GameModuleComponents.Generated.cpp", registration.str()))
        writeFailed = true;
    if (!ReportWrite(opts.csOutputRoot / "Components.Generated.cs", csComponents.str()))
        writeFailed = true;
    if (!ReportWrite(opts.csOutputRoot / "InternalCalls.Generated.cs", csInternalCalls.str()))
        writeFailed = true;

    std::cout << "OloHeaderTool: Done.\n";
    return finish(writeFailed);
}

static void PrintUsage()
{
    std::cerr << "Usage:\n"
                 "  Engine mode — the engine's own components and bindings:\n"
                 "    OloHeaderTool <scan_dir> <cpp_out_dir> <cs_out_dir> <scene_out_dir> "
                 "<savegame_out_dir> <mcp_out_dir> <visualscript_out_dir> [options]\n"
                 "\n"
                 "  Module mode — one native game module, into an output root of its own:\n"
                 "    OloHeaderTool --module <name> --namespace <namespace> --engine-scan <dir>\n"
                 "                  --module-scan <dir> --cpp-out <dir> --cs-out <dir> [options]\n"
                 "\n"
                 "    --module <name>       Selects module mode; the module's name. The positional\n"
                 "                          engine-mode directories are then not accepted.\n"
                 "    --namespace <name>    The one C++ namespace every module component is declared\n"
                 "                          in; also the C# namespace of the generated classes.\n"
                 "    --engine-scan <dir>   The engine source root. Read for type context only;\n"
                 "                          nothing is generated for it.\n"
                 "    --module-scan <dir>   The module's source root.\n"
                 "    --cpp-out <dir>       Receives GameModuleComponents.Generated.cpp.\n"
                 "    --cs-out <dir>        Receives Components.Generated.cs and\n"
                 "                          InternalCalls.Generated.cs.\n"
                 "    All six are required.\n"
                 "\n"
                 "Options (both modes, both opt-in, so the tool stays usable standalone):\n"
                 "  --depfile <path>  Write a Make-format depfile naming every header the scan\n"
                 "                    depends on, for add_custom_command(DEPFILE).\n"
                 "                    Requires --stamp, which supplies the rule's target.\n"
                 "  --stamp <path>    Refresh a stamp file on success — the custom command's\n"
                 "                    declared OUTPUT (the generated files themselves are only\n"
                 "                    rewritten when their content changes, so they cannot serve).\n";
}

static int RunTool(int argc, char* argv[]);

// A std::filesystem or allocation failure would otherwise end the build step in
// std::terminate with no message.
int main(int argc, char* argv[])
{
    try
    {
        return RunTool(argc, argv);
    }
    catch (const std::exception& e)
    {
        std::cerr << "ERROR: OloHeaderTool stopped on an exception: " << e.what() << "\n";
        return 1;
    }
}

static int RunTool(int argc, char* argv[])
{
    // --module anywhere on the command line selects module mode (issue #1731), which
    // has its own argument grammar and shares no output with what follows.
    for (int i = 1; i < argc; ++i)
    {
        if (std::string_view(argv[i]) == "--module")
            return RunModuleMode(argc, argv);
    }

    if (argc < 8)
    {
        PrintUsage();
        return 1;
    }

    fs::path scanDir = argv[1];
    fs::path cppOutDir = argv[2];
    fs::path csOutDir = argv[3];
    fs::path sceneOutDir = argv[4];
    fs::path saveGameOutDir = argv[5];
    fs::path mcpOutDir = argv[6];
    fs::path visualScriptOutDir = argv[7];

    fs::path depfilePath;
    fs::path stampPath;
    for (int i = 8; i < argc; ++i)
    {
        const std::string_view arg = argv[i];
        fs::path* target = nullptr;
        if (arg == "--depfile")
            target = &depfilePath;
        else if (arg == "--stamp")
            target = &stampPath;
        else
        {
            std::cerr << "ERROR: Unknown option '" << arg << "'\n";
            PrintUsage();
            return 1;
        }
        if (i + 1 >= argc)
        {
            std::cerr << "ERROR: " << arg << " requires a path argument\n";
            return 1;
        }
        *target = argv[++i];
    }

    // A depfile needs exactly one rule target, and that target must be the custom
    // command's first declared OUTPUT or the build tool silently treats the rule as
    // permanently dirty. The stamp is that output, so refuse the half-configured
    // combination rather than emitting a depfile nothing will match.
    if (!depfilePath.empty() && stampPath.empty())
    {
        std::cerr << "ERROR: --depfile requires --stamp (the depfile's rule target)\n";
        return 1;
    }

    if (!fs::exists(scanDir))
    {
        std::cerr << "ERROR: Scan directory does not exist: " << scanDir << "\n";
        return 1;
    }

    std::cout << "OloHeaderTool: Scanning " << scanDir << " ...\n";

    // Walk the tree up front and bail on a filesystem failure, BEFORE any collector
    // can act on a partial result. A truncated walk is indistinguishable from
    // "those components were deleted", so letting it through would overwrite the
    // generated lists with a subset — silent data loss dressed up as a clean build.
    ScannedHeaders(scanDir);
    if (g_ScanFailed)
    {
        std::cerr << "ERROR: The scan of " << scanDir
                  << " did not complete; refusing to regenerate from a partial file list.\n";
        return 1;
    }

    // Both exits below (the no-OLO_PROPERTY early-out and the normal end) funnel
    // through this, so the build-graph bookkeeping cannot be skipped by adding a
    // return path. The depfile is written even on failure — it is what tells the
    // build tool to try again — while the stamp is written only on success.
    auto FinishEngineMode = [&](bool errors) -> int
    {
        return FinishBuildGraphOutputs(depfilePath, stampPath, errors,
                                       "these are covered by explicit DEPENDS in tools/OloHeaderTool/CMakeLists.txt");
    };

    auto components = ParseHeaders(scanDir);
    const auto mcpProperties = components;
    for (auto& component : components)
        std::erase_if(component.properties, [](const PropertyDef& property)
                      { return property.mcpOnly; });

    // The AllComponents tuple is generated from `struct *Component` definitions and
    // is independent of OLO_PROPERTY — emit it before the no-properties early-out so
    // it is always written, even for a tree with components but no scripting props.
    auto componentStructs = CollectComponentStructs(scanDir);

    bool errors = false;

    if (componentStructs.empty())
    {
        // Almost certainly a misconfiguration (wrong scan dir, IO failure walking
        // the tree) — NOT a legitimately component-free engine. Writing an empty
        // `ComponentGroup<>` would silently strip every component from scene copy /
        // prefab / HasComponent<T>() registration. Refuse: leave the existing good
        // generated file untouched and fail the build loudly instead.
        std::cerr << "ERROR: No `struct *Component` definitions found under " << scanDir
                  << " — refusing to overwrite AllComponents.Generated.inl with an empty "
                     "tuple. Is the scan dir correct?\n";
        errors = true;
    }
    else
    {
        std::cout << "OloHeaderTool: Found " << componentStructs.size()
                  << " component structs (" << kComponentsNotInTuple.size()
                  << " excluded from the tuple, " << kComponentsNotInSaveGame.size()
                  << " excluded from save-games)\n";
        // The full data-member scan (ClassifyComponents), done before ANY write so
        // that a check on its result can refuse the whole run: the scene
        // serializer persists every field, not just script-exposed ones, and the
        // enum-type set lets the field parser recognise enum-typed members (which
        // round-trip as an int) instead of treating them as unknown non-trivial.
        std::vector<std::string> headerContents;
        for (const auto& headerPath : ScannedHeaders(scanDir))
        {
            std::ifstream file(headerPath);
            if (file.is_open())
                headerContents.emplace_back(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        }
        std::vector<std::string_view> headerSources;
        headerSources.reserve(headerContents.size());
        for (const auto& content : headerContents)
            headerSources.emplace_back(content);
        const auto componentFields = OloHeaderTool::ClassifyComponents(headerSources);
        if (!CheckSceneBinaryComponentIds(componentFields))
            return FinishEngineMode(true);

        if (!WriteAllComponentsTuple(sceneOutDir, componentStructs))
            errors = true;
        if (!WriteComponentTypeVisitor(sceneOutDir, componentStructs))
            errors = true;
        // Same non-empty componentStructs guard as the tuple: an empty save-game
        // list would silently drop EVERY component from every save-game.
        if (!WriteSaveGameComponentLists(saveGameOutDir, componentStructs))
            errors = true;
        // Same guard again: an empty handler list would drop every component's
        // OnComponentAdded/Removed specialization → a wall of engine/editor link
        // errors. Written to the same Scene/Generated dir as the tuple.
        if (!WriteSceneComponentHandlerLists(sceneOutDir, componentStructs))
            errors = true;
        // Scene-serializer per-component serialize/deserialize blocks.
        if (!WriteSceneSerializerBlocks(sceneOutDir, componentFields))
            errors = true;
        // The MCP `olo_entity_set_field` registry (issue #607) — same field scan,
        // a different consumer: every public, JSON-coercible member of every
        // component (including the ones the serializer keeps hand-written, whose
        // recognised fields the scan still collects).
        if (!WriteMcpFieldRegistry(mcpOutDir, componentFields, mcpProperties))
            errors = true;
        // The engine-side component-field registry behind the visual-script
        // Get/Set Field nodes (issue #793) - the same scan again, for a consumer
        // that must work without the editor linked (OloRuntime, OloServer).
        if (!WriteVisualScriptFieldRegistry(visualScriptOutDir, componentFields))
            errors = true;
    }

    if (components.empty())
    {
        std::cout << "OloHeaderTool: No OLO_PROPERTY() annotations found. Writing empty stubs.\n";
        auto const stub = "// Auto-generated by OloHeaderTool — DO NOT EDIT MANUALLY\n"
                          "// No OLO_PROPERTY() annotations found.\n";
        // Write empty generated files to avoid leaving stale content from previous runs
        if (WriteIfChanged(cppOutDir / "ScriptGlueBindings.inl", stub) == WriteResult::Failed)
            errors = true;
        if (WriteIfChanged(cppOutDir / "ScriptGlueRegistrations.inl", stub) == WriteResult::Failed)
            errors = true;
        if (WriteIfChanged(csOutDir / "Scene" / "Components.Generated.cs", stub) == WriteResult::Failed)
            errors = true;
        if (WriteIfChanged(csOutDir / "InternalCalls.Generated.cs", stub) == WriteResult::Failed)
            errors = true;
        return FinishEngineMode(errors);
    }

    // Count stats
    int totalProps = 0;
    for (auto const& comp : components)
        totalProps += static_cast<int>(comp.properties.size());

    std::cout << "OloHeaderTool: Found " << components.size() << " components, "
              << totalProps << " properties (" << totalProps * 2 << " getter/setter pairs)\n";

    // Generate C++ bindings
    {
        std::ostringstream ss;
        EmitCppBindings(ss, components);
        auto path = cppOutDir / "ScriptGlueBindings.inl";
        switch (WriteIfChanged(path, ss.str()))
        {
            case WriteResult::Written:
                std::cout << "  Wrote " << path << "\n";
                break;
            case WriteResult::Unchanged:
                std::cout << "  " << path << " (unchanged)\n";
                break;
            case WriteResult::Failed:
                std::cerr << "  FAILED " << path << "\n";
                errors = true;
                break;
        }
    }

    // Generate C++ registrations
    {
        std::ostringstream ss;
        EmitCppRegistrations(ss, components);
        auto path = cppOutDir / "ScriptGlueRegistrations.inl";
        switch (WriteIfChanged(path, ss.str()))
        {
            case WriteResult::Written:
                std::cout << "  Wrote " << path << "\n";
                break;
            case WriteResult::Unchanged:
                std::cout << "  " << path << " (unchanged)\n";
                break;
            case WriteResult::Failed:
                std::cerr << "  FAILED " << path << "\n";
                errors = true;
                break;
        }
    }

    // Generate C# Components
    {
        std::ostringstream ss;
        EmitCsComponents(ss, components);
        auto path = csOutDir / "Scene" / "Components.Generated.cs";
        switch (WriteIfChanged(path, ss.str()))
        {
            case WriteResult::Written:
                std::cout << "  Wrote " << path << "\n";
                break;
            case WriteResult::Unchanged:
                std::cout << "  " << path << " (unchanged)\n";
                break;
            case WriteResult::Failed:
                std::cerr << "  FAILED " << path << "\n";
                errors = true;
                break;
        }
    }

    // Generate C# InternalCalls
    {
        std::ostringstream ss;
        EmitCsInternalCalls(ss, components);
        auto path = csOutDir / "InternalCalls.Generated.cs";
        switch (WriteIfChanged(path, ss.str()))
        {
            case WriteResult::Written:
                std::cout << "  Wrote " << path << "\n";
                break;
            case WriteResult::Unchanged:
                std::cout << "  " << path << " (unchanged)\n";
                break;
            case WriteResult::Failed:
                std::cerr << "  FAILED " << path << "\n";
                errors = true;
                break;
        }
    }

    std::cout << "OloHeaderTool: Done.\n";
    return FinishEngineMode(errors);
}
