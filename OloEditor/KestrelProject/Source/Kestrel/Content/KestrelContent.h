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
#include "OloEngine/Core/Base.h"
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
    // Per expense category, in minor units. A full month of unpaid energy
    // and maintenance for every lift must fit in the policy view's i64.
    inline constexpr i64 kMaxHourlyLiftCost = 500'000'000'000;
    // Construction works priced by size: trails, grading and forest clearing (#1990).
    inline constexpr std::string_view kWork = "Work";
    // The level ground under a building or a lift station (#2157).
    inline constexpr std::string_view kPad = "Pad";
    inline constexpr std::string_view kPisteRule = "PisteRule";
    // A kind of fun run: what may be built, what it costs and which lifts carry its guests (#2185).
    inline constexpr std::string_view kFunRun = "FunRun";
    inline constexpr std::string_view kTechNode = "TechNode";
    inline constexpr std::string_view kPassProduct = "PassProduct";
    inline constexpr std::string_view kLoanProduct = "LoanProduct";
    inline constexpr i64 kMaxOperatorWage = 1'000'000; // minor units per hour
    inline constexpr std::string_view kEconomyModel = "EconomyModel";
    inline constexpr std::string_view kSkiSchoolModel = "SkiSchoolModel";
    inline constexpr std::string_view kClimateMonth = "ClimateMonth";
    inline constexpr std::string_view kClimateStation = "ClimateStation";

    // KESTREL's schemas, in no particular order (the database sorts them).
    [[nodiscard]] OloEngine::TArray<OloEngine::ContentTypeSchema> MakeSchemas();

    // Declares the scheme and the schemas to the engine.
    void RegisterContent(OloEngine::GameModuleRegistry& registry);

    // The world's pinned content. On refusal or absence, outReason describes why.
    [[nodiscard]] OloEngine::Ref<OloEngine::ContentDatabase> ForScene(const OloEngine::Scene& scene,
                                                                      std::string* outReason = nullptr);
} // namespace Kestrel::Content
