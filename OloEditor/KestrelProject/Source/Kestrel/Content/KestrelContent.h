#pragma once

// KESTREL's content definitions (issue #1843): the schemas of its
// definition types and the one place the game reads its content from.
//
// The definitions are data, `.olocontent` files under Assets/Content/; the engine
// loads them through AssetManager, checks them against these schemas and
// fingerprints the result (OloEngine/Content/, docs/guides/content-definitions.md).
// Adding or changing a definition is a data edit. Adding or changing a FIELD is a
// schema change here, which bumps that type's version.
//
// The schemas, the ID rules and what each field means are written down in
// OloEditor/KestrelProject/docs/validation/content-definitions.md.

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Content/ContentDatabase.h"
#include "OloEngine/Content/ContentSchema.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Project/GameModule/GameModule.h"

#include <optional>
#include <string>
#include <string_view>

namespace Kestrel::Content
{
    // The scheme every KESTREL content fingerprint carries.
    inline constexpr std::string_view kScheme = "kestrel-content";

    // The definition types and the ID prefix each one's IDs start with.
    inline constexpr std::string_view kBuilding = "Building";
    inline constexpr std::string_view kLiftType = "LiftType";
    inline constexpr std::string_view kPisteRule = "PisteRule";
    inline constexpr std::string_view kTechNode = "TechNode";
    inline constexpr std::string_view kClimateMonth = "ClimateMonth";
    inline constexpr std::string_view kClimateStation = "ClimateStation";

    // KESTREL's schemas, in no particular order (the database sorts them).
    [[nodiscard]] OloEngine::TArray<OloEngine::ContentTypeSchema> MakeSchemas();

    // Declares the scheme and the schemas to the engine.
    void RegisterContent(OloEngine::GameModuleRegistry& registry);

    // ── What saves (#1755), traces (#1849), experiments (#1848) and feedback
    //    reports (#1852) record ────────────────────────────────────────────
    // Each records the fingerprint, and may record the IDs of the definitions a
    // result depended on. Game thread: the first read after a definition file
    // changed loads it.

    // The content the game runs on; null when it was refused or is absent
    // (`outReason`, when given, then says why as a full sentence).
    [[nodiscard]] OloEngine::Ref<OloEngine::ContentDatabase> Current(std::string* outReason = nullptr);

    // The fingerprint of Current(): "kestrel-content-v1:<16 hex digits>" in print.
    [[nodiscard]] std::optional<OloEngine::ContentFingerprint> CurrentFingerprint(std::string* outReason = nullptr);

    // Every definition ID of `type` (every type when empty), ascending. Empty when
    // there is no content.
    [[nodiscard]] OloEngine::TArray<OloEngine::FString> CurrentIds(std::string_view type = {});
} // namespace Kestrel::Content
