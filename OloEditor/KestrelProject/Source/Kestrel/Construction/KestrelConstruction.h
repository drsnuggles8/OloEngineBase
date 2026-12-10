#pragma once

#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Ledger/KestrelLedgerTypes.h"

#include "OloEngine/Content/ContentDatabase.h"
#include "OloEngine/Project/GameModule/GameCommands.h"

#include <optional>
#include <string_view>

namespace OloEngine
{
    class CanonicalHasher;
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::Construction
{
    inline constexpr Ledger::BookKey kBook{ 1, 1 };
    inline constexpr u64 kStartCamera = 173'000'000'000'001;
    inline constexpr u64 kStartTerrain = 173'000'000'000'003;
    inline constexpr std::string_view kPlace = "Kestrel.PlaceBuilding";
    inline constexpr std::string_view kUndo = "Kestrel.UndoConstruction";
    inline constexpr std::string_view kRedo = "Kestrel.RedoConstruction";
    inline constexpr std::string_view kTest = "Kestrel.TestConstruction";
    inline constexpr std::string_view kOpen = "Kestrel.OpenConstruction";
    inline constexpr std::string_view kClose = "Kestrel.CloseConstruction";
    inline constexpr std::string_view kSetClosures = "Kestrel.SetConstructionClosures";
    inline constexpr std::string_view kModify = "Kestrel.ModifyBuilding";
    inline constexpr std::string_view kDemolish = "Kestrel.DemolishConstruction";
    inline constexpr std::string_view kBuildingsView = "Kestrel.Buildings";
    inline constexpr std::string_view kHistoryView = "Kestrel.ConstructionHistory";
    // One row: ResortId and OwnerId of kBook, the ledger book the site pays from.
    inline constexpr std::string_view kSiteView = "Kestrel.ConstructionSite";

    // X and Z are authored absolute coordinates. The quoted price is checked
    // against the definition named by the stable handle.
    // Persistent history stores the stable ID and resolves it afresh on redo.
    struct PlacementCommand
    {
        OloEngine::ContentRef Definition;
        u64 Object = 0; // Zero on placement, target ID on structural modification.
        SiteUse Uses;
        f32 X = 0.0f;
        f32 Z = 0.0f;
        Ledger::Money QuotedCost = 0;
    };
    static_assert(sizeof(PlacementCommand) == 56);

    struct ObjectCommand
    {
        u64 Id = 0; // Zero selects the top history entry for undo/redo.
    };

    struct ClosuresCommand
    {
        u64 Id = 0;
        u32 Mask = 0;
        u32 Reserved = 0;
    };
    static_assert(sizeof(ClosuresCommand) == 16);

    struct Availability
    {
        Lifecycle Status;
        bool EverOpened;
        u32 Closures;

        [[nodiscard]] bool AcceptsOrdinaryGuests() const
        {
            return Status == Lifecycle::Green && Closures == 0;
        }
        [[nodiscard]] bool AllowsPassengerRevenue() const
        {
            return AcceptsOrdinaryGuests();
        }
    };

    [[nodiscard]] const KestrelConstructionComponent* Find(const OloEngine::Scene& scene);
    [[nodiscard]] std::optional<Availability> QueryAvailability(const OloEngine::Scene& scene, u64 id);
    void Digest(const OloEngine::Scene& scene, OloEngine::CanonicalHasher& hasher);
    void RegisterOpeningCapital(OloEngine::GameModuleRegistry& registry);
    void StartWorld(OloEngine::Scene& scene);
    void RebaseWorld(OloEngine::Scene& scene, const glm::vec3& shift);
    void Register(OloEngine::GameModuleRegistry& registry);

    // Fault points for transaction tests. Gameplay commands always use None.
    enum class FailureAt
    {
        None,
        Dependencies,
        Rights,
        Land,
        Terrain,
        Forest,
        Money,
    };
    [[nodiscard]] OloEngine::GameCommandVerdict Place(OloEngine::Scene& scene, const PlacementCommand& command,
                                                      FailureAt failure = FailureAt::None);
} // namespace Kestrel::Construction
