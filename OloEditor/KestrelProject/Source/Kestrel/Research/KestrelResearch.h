#pragma once

// KESTREL research and the 1950s tech tree (issue #1752).
//
// The tree is content: TechNode definitions (Assets/Content/TechTree.olocontent,
// schema in KestrelContent.cpp) with a first year, a research cost and
// prerequisites. Buildings and lift types name the nodes they need in their
// RequiresTech field. Nothing here hard-codes a technology.
//
// A node's Year is the winter it comes with: it is there from the 1 November before that year begins, so that a
// player can build with it before the season (D-37). kArrivalMonth and kArrivalDay below are the only place that
// holds the day.
//
// A node is UNLOCKED when the resort has researched it, or when it costs nothing,
// its year has come and every prerequisite is unlocked (the technology a 1950
// resort starts with). A node is researchable when its year has come (by the
// clock's date, never a wall clock), every prerequisite is
// unlocked and the resort can pay. Research is the Kestrel.ResearchTechnology
// command, so it is journalled and replayed like every other command, and its
// cost posts to the resort ledger as a Research expense.
//
// The contract (statuses, views, refusals, save and digest) is written up in
// OloEditor/KestrelProject/docs/gameplay/research.md.

#include "Kestrel/Ledger/KestrelLedgerTypes.h"
#include "Kestrel/Research/KestrelResearchComponent.h"

#include "OloEngine/Containers/String.h"
#include "OloEngine/Content/ContentDatabase.h"
#include "OloEngine/Project/GameModule/GameCommands.h"

#include <span>
#include <string>
#include <string_view>

namespace OloEngine
{
    class CanonicalHasher;
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::Research
{
    // New technology comes on this day, before the season: a node of Year 1952 on 1 November 1951.
    inline constexpr u32 kArrivalMonth = 11;
    inline constexpr u32 kArrivalDay = 1;

    // The command that researches one technology.
    inline constexpr std::string_view kResearchCommand = "Kestrel.ResearchTechnology";

    // One row per TechNode, by ID ascending: NodeKey (u64, the node's ContentRef),
    // Status (u32, NodeStatus), Year (i32), Cost (i64, ledger minor units),
    // FirstDay (i32, the first day it can be had in this world as 19511101: the day it
    // comes, or the day the world began when that is later),
    // ResearchedAt (u64, the simulated second it was researched; zero also when it
    // was not, so read Status to tell),
    // MissingPrerequisite (u64, the NodeKey of the first prerequisite that is not
    // unlocked; zero when every prerequisite is).
    inline constexpr std::string_view kNodesView = "Kestrel.Research";
    // One row per definition of a type with a RequiresTech field (Building,
    // LiftType), by ID ascending: DefinitionKey (u64), Available (u32, 1 or 0),
    // MissingTech (u64, the NodeKey of the first required node that is not
    // unlocked; zero when available). The build tools' availability predicate.
    inline constexpr std::string_view kUnlocksView = "Kestrel.Unlocks";

    inline constexpr std::string_view kPublishSystem = "Kestrel.ResearchPublish";
    inline constexpr std::string_view kStateChannel = "Kestrel.ResearchState";

    // The content field a gated definition names its technologies in.
    inline constexpr std::string_view kRequiresTechField = "RequiresTech";

    // The payload of kResearchCommand. QuotedCost is the ResearchCost the player
    // was shown, in ledger minor units; a different pinned cost refuses the
    // command rather than charging an amount the player never saw.
    struct ResearchCommand
    {
        OloEngine::ContentRef Node;
        Ledger::Money QuotedCost = 0;
    };
    static_assert(sizeof(ResearchCommand) == 16);

    // Mirrored by ResearchStatus in Assets/Scripts/Source/Research/ResearchView.cs.
    enum class NodeStatus : u32
    {
        Unlocked,          // researched, or free and its year and prerequisites have come
        Available,         // can be researched now (cash aside)
        NeedsYear,         // its first year has not come
        NeedsPrerequisite, // its year has come, a prerequisite is not unlocked
    };

    [[nodiscard]] const KestrelResearchComponent* Find(const OloEngine::Scene& scene);
    // The scene's research, created on the world entity when it has none.
    KestrelResearchComponent& Ensure(OloEngine::Scene& scene);

    // The newest Year that is here now: the calendar year, and from the arrival day on the next one.
    [[nodiscard]] i32 TechYear(const OloEngine::Scene& scene);

    // The status of one TechNode while `year` is TechYear, against `research` (null: nothing
    // researched). Unknown IDs and other definition types are NeedsPrerequisite.
    [[nodiscard]] NodeStatus StatusOf(const OloEngine::ContentDatabase& content, const KestrelResearchComponent* research,
                                      std::string_view nodeId, i32 year);

    // True when every node in `requiredTech` is unlocked now. Otherwise false,
    // and outReason (when given) says which node is missing and why, in words
    // for the player.
    [[nodiscard]] bool AreUnlocked(const OloEngine::Scene& scene, const OloEngine::ContentDatabase& content,
                                   std::span<const OloEngine::FString> requiredTech, std::string* outReason = nullptr);

    // Validates and applies one research, the command's own path. Exposed for
    // tests; gameplay submits kResearchCommand.
    [[nodiscard]] OloEngine::GameCommandVerdict Validate(const OloEngine::Scene& scene, const ResearchCommand& command);
    [[nodiscard]] OloEngine::GameCommandVerdict Apply(OloEngine::Scene& scene, const ResearchCommand& command);

    // The Kestrel.Research digest section (deterministic-core.md).
    void Digest(const OloEngine::Scene& scene, OloEngine::CanonicalHasher& hasher);

    // The component's save-game serializer, the command, the publisher and the views.
    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::Research
