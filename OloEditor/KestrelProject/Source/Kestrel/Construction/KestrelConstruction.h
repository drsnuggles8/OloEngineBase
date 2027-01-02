#pragma once

#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Construction/KestrelConstructionPad.h"
#include "Kestrel/Ledger/KestrelLedgerTypes.h"
#include "Kestrel/Lifts/KestrelLiftLine.h"

#include "OloEngine/Content/ContentDatabase.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Project/GameModule/GameCommands.h"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace OloEngine
{
    class CanonicalHasher;
    class Entity;
    class GameModuleRegistry;
    class MeshSource;
    class Scene;
} // namespace OloEngine

namespace Kestrel::Clock
{
    struct SceneListener;
}

namespace Kestrel::Construction
{
    inline constexpr Ledger::BookKey kBook{ 1, 1 };
    // How long after it was built an open building can still be undone for its full price, in simulated seconds.
    inline constexpr u64 kUndoSeconds = 15 * 60;
    // The records a save can hold, undone ones included.
    inline constexpr u32 kMaxRecords = 1u << 20;
    inline constexpr std::string_view kPlace = "Kestrel.PlaceConstruction";
    inline constexpr std::string_view kUndo = "Kestrel.UndoConstruction";
    inline constexpr std::string_view kRedo = "Kestrel.RedoConstruction";
    inline constexpr std::string_view kTest = "Kestrel.TestConstruction";
    inline constexpr std::string_view kOpen = "Kestrel.OpenConstruction";
    inline constexpr std::string_view kClose = "Kestrel.CloseConstruction";
    inline constexpr std::string_view kSetClosures = "Kestrel.SetConstructionClosures";
    inline constexpr std::string_view kModify = "Kestrel.ModifyConstruction";
    inline constexpr std::string_view kExtend = "Kestrel.ExtendConstruction";
    inline constexpr std::string_view kDemolish = "Kestrel.DemolishConstruction";
    // One row per present record: Id, Kind, DefinitionKey, Center, Size, Paid,
    // Lifecycle, Closures, BuiltAt, Extended.
    inline constexpr std::string_view kRecordsView = "Kestrel.ConstructionRecords";
    // One row: Undo (entries on the undo stack), Undoable (those an undo could
    // still reverse: never opened or, for a building, built less than kUndoSeconds ago,
    // and nothing present depends on them) and Redo.
    inline constexpr std::string_view kHistoryView = "Kestrel.ConstructionHistory";
    // One row: ResortId and OwnerId of kBook, the ledger book the site pays from.
    inline constexpr std::string_view kSiteView = "Kestrel.ConstructionSite";

    [[nodiscard]] constexpr std::string_view KindName(Kind kind)
    {
        switch (kind)
        {
            case Kind::Building:
                return "building";
            case Kind::Lift:
                return "lift";
            case Kind::Trail:
                return "piste";
            case Kind::Grade:
                return "grading";
            case Kind::Clear:
                return "forest clearing";
        }
        return "construction";
    }

    // Places (Object 0) or replaces (Object set) one record of any kind. The
    // quoted price is checked against the definition named by the stable handle;
    // persistent history stores the stable ID and resolves it afresh on redo.
    //   Building: one point, the anchor; the definition's Size gives the rectangle,
    //     which TargetHeight turns about the vertical axis, in radians.
    //   Lift: a corridor of HalfWidth from its bottom station (the first point) to
    //     its top station (the last), with any towers the player pinned on that line
    //     between them; TargetHeight is the metres every tower is raised above
    //     the type's lowest. The line is engineered (#1741, KestrelLiftLine.h).
    //   Trail: a corridor of HalfWidth along PointCount points.
    //   Grade: a convex polygon (HalfWidth 0) or a corridor, brought to TargetHeight.
    //   Clear: a convex polygon or a corridor.
    // X and Z are authored absolute coordinates. Uses names the records this one
    // relies on; the quote (Construction_GetPlacementQuote, QuotePlacement) says
    // which grade and clear the footprint lies on. Unused fields must be zero.
    struct PlacementCommand
    {
        OloEngine::ContentRef Definition;
        u64 Object = 0; // Zero on placement, the target ID on a paid replacement.
        SiteUse Uses;
        Ledger::Money QuotedCost = 0;
        u32 Kind = 0; // Construction::Kind
        u32 PointCount = 0;
        f32 HalfWidth = 0.0f;
        f32 TargetHeight = 0.0f;
        std::array<glm::vec2, kMaxShapePoints> Points{};
    };
    static_assert(sizeof(PlacementCommand) == 192);

    // A building placement at one anchor point: the build mode's command.
    [[nodiscard]] PlacementCommand BuildingAt(OloEngine::ContentRef definition, Ledger::Money quotedCost, f32 x, f32 z, f32 heading = 0.0f);
    // A placement of `kind` along or around `points` (at most kMaxShapePoints):
    // a corridor when halfWidth is above zero, a convex polygon otherwise.
    [[nodiscard]] PlacementCommand ShapeAt(Kind kind, OloEngine::ContentRef definition, Ledger::Money quotedCost,
                                           std::span<const glm::vec2> points, f32 halfWidth, f32 targetHeight = 0.0f);

    struct ObjectCommand
    {
        u64 Id = 0; // Zero: undo the newest undoable entry, or redo the top redo entry.
    };

    struct ClosuresCommand
    {
        u64 Id = 0;
        u32 Mask = 0;
        u32 Reserved = 0;
    };
    static_assert(sizeof(ClosuresCommand) == 16);

    // A record's lifecycle as anything that follows it reads it: the piste
    // network's elements, lifts and buildings bind to a record by its ID and
    // query this, whatever the record's kind.
    struct Availability
    {
        Construction::Kind Kind;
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

    // Why something that is not green takes no guests, one sentence; empty for green.
    [[nodiscard]] std::string_view Describe(Lifecycle status);
    // The same for the temporary closures of a green one: "Closed for now: weather."; empty without any.
    [[nodiscard]] std::string DescribeClosures(u32 closures);

    // What a placement would cost and rely on, or why it is refused.
    struct PlacementQuote
    {
        OloEngine::GameCommandVerdict Verdict;
        Ledger::Money Cost = 0;
        // The world height of the anchor's ground; a building's centre height.
        f32 CenterY = 0.0f;
        // The grade and clear the footprint lies on, to send as Uses.
        SiteUse Required;
        // The level ground it stands on (#2157): a building's pad, or a lift's pad
        // under each station, bottom first. Cost includes Earthworks, the price of
        // the ground they move; 0 where it is level already.
        OloEngine::TArray<GroundPad> Pads;
        Ledger::Money Earthworks = 0;
        // Lift: the price and area (m²) of natural, not-yet-cleared forest cleared
        // at its stations and along its line, in Cost too; 0 on open snow or where
        // other constructions have cleared it already.
        Ledger::Money Clearing = 0;
        f64 ClearedArea = 0.0;
        // Lift: the engineered line (stations, towers, length, rise, least
        // clearance) once the engineering accepted it, and which of its checks
        // refused it, if one did (#1741).
        std::optional<LiftLine::Layout> Line;
        LiftLine::Refusal LiftRefusal = LiftLine::Refusal::None;
    };

    // A present corridor record's centre line on the ground: what a lift or a
    // trail built on it must agree with.
    struct RecordLine
    {
        OloEngine::FString Definition;
        // Each segment's length between the ground under its two points, summed.
        f64 Length = 0.0;
        // The ground's height at the last point less its height at the first.
        f64 Rise = 0.0;
    };

    // Every refusal the player can meet is one or two short sentences in plain words: what is wrong, and
    // what to do about it (#2206, KestrelRefusals). A command no tool of the game sends, or a scenario
    // that was authored wrong, is a fault instead: those words are for whoever wrote it.
    [[nodiscard]] OloEngine::GameCommandVerdict Fault(std::string_view reason);

    [[nodiscard]] const KestrelConstructionComponent* Find(const OloEngine::Scene& scene);
    [[nodiscard]] std::optional<Availability> QueryAvailability(const OloEngine::Scene& scene, u64 id);
    // Empty unless `id` is a present record with a corridor footprint whose ground can be read.
    [[nodiscard]] std::optional<RecordLine> LineOf(const OloEngine::Scene& scene, u64 id);
    // A present lift-kind record's line as it was built: its stations and towers.
    [[nodiscard]] std::optional<LiftLine::Layout> LiftLineOf(const OloEngine::Scene& scene, u64 id);
    // The ground's world height at an absolute X/Z point, present grades applied.
    [[nodiscard]] std::optional<f32> GroundHeight(const OloEngine::Scene& scene, glm::vec2 point);
    // Whether a present clear-kind record clears the forest at an absolute X/Z point.
    [[nodiscard]] bool IsForestCleared(const OloEngine::Scene& scene, glm::vec2 point);
    // The preview of a placement: the command's validation, with a preview
    // terrain read, and what it would cost and rely on. It reports the current
    // price whatever the command's QuotedCost says: a tool quotes, then sends
    // that price.
    [[nodiscard]] PlacementQuote QuotePlacement(const OloEngine::Scene& scene, const PlacementCommand& command);
    // The pads of the build tools' last preview, for the script to draw: one per
    // process, as there is one build tool.
    [[nodiscard]] OloEngine::TArray<GroundPad>& PreviewPads();
    // The record kUndo takes back when it names none, or 0. It reads the ground: for a click, not for a frame.
    [[nodiscard]] u64 NextUndoable(const OloEngine::Scene& scene);
    // What kUndo or kDemolish of a record closes besides it, for the question before it: open pistes that lose their
    // last way up, and whether it waits for people on it first. For kUndo, ID 0 is NextUndoable. For a click as well.
    struct DeparturePreview
    {
        u64 Record = 0;
        u32 Closing = 0;
        bool Waits = false;
    };
    [[nodiscard]] DeparturePreview PreviewDeparture(const OloEngine::Scene& scene, u64 id, bool undo);
    // Whether kUndo would take this record back.
    [[nodiscard]] bool IsUndoable(const OloEngine::Scene& scene, u64 id);
    void Digest(const OloEngine::Scene& scene, OloEngine::CanonicalHasher& hasher);
    // Gives a drawn building the one LOD chain all buildings of its model share.
    void ShareLods(OloEngine::Scene& scene, OloEngine::Entity building, const OloEngine::Ref<OloEngine::MeshSource>& model);
    void RegisterSiteSetup(OloEngine::GameModuleRegistry& registry);
    void StartWorld(OloEngine::Scene& scene);
    void RebaseWorld(OloEngine::Scene& scene, const glm::vec3& shift);
    // Whether its extension can still be undone for its full price (kUndoSeconds). An undo then takes that, not the building.
    [[nodiscard]] bool CanStillUndoExtension(const OloEngine::Scene& scene, const Record& record);
    // Whether taking it away is an undo, for its full price: it never opened, or it is a building of the last kUndoSeconds.
    [[nodiscard]] bool GivesMoneyBack(const OloEngine::Scene& scene, const Record& record);
    // Opens a lift when its test ends, and puts a building into service once it can no longer be undone.
    [[nodiscard]] Clock::SceneListener ClockListener();
    void Register(OloEngine::GameModuleRegistry& registry);

    // ── The drawn buildings (#1930) ─────────────────────────────────────────
    // A building has snow on its roof while snow lies where it stands (#2165): from the first depth
    // on, and until less than the second is left, so that a thaw does not make roofs flicker.
    // Presentation: no save and no digest holds it.
    inline constexpr f32 kRoofSnowFrom = 0.08f;
    inline constexpr f32 kRoofSnowUntil = 0.04f;
    [[nodiscard]] bool KeepsRoofSnow(bool shown, f32 depthMetres);
    // Brings the drawn buildings up to date: after a change of the site, and once for every hour of snow.
    // The game calls it every step while it has a window; a test or a capture without one calls it itself.
    void DrawBuildings(OloEngine::Scene& scene);
    // Whether a building is drawn as one with snow on its roof; nothing while it is not drawn.
    [[nodiscard]] std::optional<bool> HasRoofSnow(const OloEngine::Scene& scene, u64 id);

    // Fault points for transaction tests. Gameplay commands always use None.
    // Each stage fails after it has written its part into the drafts: Terrain
    // after the record's terrain delta, Forest after its forest delta, Money
    // after the ledger posting.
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
    // Kestrel.PlaceConstruction's own validation, for a command that places a
    // record as one of its steps (Kestrel.BuildLift).
    [[nodiscard]] OloEngine::GameCommandVerdict ValidatePlace(const OloEngine::Scene& scene, const PlacementCommand& command);
} // namespace Kestrel::Construction
