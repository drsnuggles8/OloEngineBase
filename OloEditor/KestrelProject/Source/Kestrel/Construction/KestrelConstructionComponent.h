#pragma once

#include "Kestrel/FunAreas/KestrelFunRunShape.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Scene/ComponentReflection.h"

#include <glm/glm.hpp>
#include <atomic>
#include <memory>
#include <optional>

namespace Kestrel::Arrival
{
    struct Valley;
}

namespace Kestrel::Construction
{
    struct GroundCache;
    std::shared_ptr<GroundCache> CreateGroundCache();

    struct ParcelRootPosition
    {
        glm::vec3 Authored{ 0.0f };
        glm::vec3 Rebased{ 0.0f };
    };

    // Cached view rating for one fun run (FunRuns::Publish): recomputed only when its
    // geometry, snow, wear or content slope limit changes.
    struct RunRatingCache
    {
        u64 Id = 0;
        u64 Key = 0;
        FunRuns::Warning Worst = FunRuns::Warning::None;
        u32 Fun = 0;
    };

    enum class Lifecycle : u8
    {
        Red,
        Yellow,
        Green,
    };

    // What a construction record builds. Every kind goes through the same
    // lifecycle, payments, undo and demolition; the kind decides the definition
    // type it is priced from, its footprint's shape, which other records it may
    // not overlap, and its effect on the ground.
    enum class Kind : u8
    {
        Building, // a Building definition; a rectangle around the anchor point
        Lift,     // a LiftType definition; a corridor along the line
        Trail,    // a Work definition; a corridor along the centre line
        Grade,    // a Work definition; reshapes the ground to a target height
        Clear,    // a Work definition; clears the forest in its footprint
        Run,      // a FunRun definition; a toboggan run along the drawn line (#2185)
    };
    inline constexpr u8 kKindCount = 6;

    enum Closure : u32
    {
        Daily = 1u << 0,
        Weather = 1u << 1,
        Safety = 1u << 2,
    };
    inline constexpr u32 kClosureMask = Daily | Weather | Safety;

    // A process-unique, never repeated stamp for the site's grade and clear
    // effects: every committed change and every load takes a new one, so a cache
    // keyed on it cannot mistake one world's records for another's (scene copies
    // share the ground cache).
    inline u64 NextEffectStamp()
    {
        static std::atomic<u64> s_Stamp{ 0 };
        return ++s_Stamp;
    }

    // The most points a footprint has: a placement command carries them inline.
    inline constexpr u32 kMaxShapePoints = 16;

    // Records this one relies on. Support is any older record; TerrainSource is
    // the grade-kind record and ForestSource the clear-kind record the footprint
    // lies on, or zero when it lies on none.
    struct SiteUse
    {
        u64 Support = 0;
        u64 TerrainSource = 0;
        u64 ForestSource = 0;
    };

    // Absolute X/Z points. HalfWidth zero: a convex polygon, counter-clockwise
    // seen from above (+Y). HalfWidth above zero: a corridor of that half width
    // along the open polyline through the points.
    struct Footprint
    {
        OloEngine::TArray<glm::vec2> Points;
        f32 HalfWidth = 0.0f;

        [[nodiscard]] bool IsCorridor() const
        {
            return HalfWidth > 0.0f;
        }
    };

    // A ground change: one offset per height-field sample of the parcel, in the
    // field's normalised height units, over the sample rectangle
    // [X0, X0 + Width) x [Z0, Z0 + Depth), row-major along X. Samples it leaves
    // alone carry zero. Authored heights plus every present record's deltas are the
    // ground every placement, foundation and undo reads, and what the renderer and
    // physics are given (ProjectGround).
    struct TerrainDelta
    {
        u32 X0 = 0;
        u32 Z0 = 0;
        u32 Width = 0;
        u32 Depth = 0;
        OloEngine::TArray<f32> Offsets;

        [[nodiscard]] bool IsEmpty() const
        {
            return Offsets.IsEmpty();
        }
    };

} // namespace Kestrel::Construction

namespace OloEngine
{
    // Here, before a record holds an array of them.
    template<>
    struct TIsTriviallyRelocatable<Kestrel::Construction::Footprint>
    {
        using Shape = Kestrel::Construction::Footprint;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Shape::Points)> && TIsTriviallyRelocatable_V<decltype(Shape::HalfWidth)>;
    };

    template<>
    struct TIsTriviallyRelocatable<Kestrel::Construction::TerrainDelta>
    {
        using Delta = Kestrel::Construction::TerrainDelta;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Delta::X0)> && TIsTriviallyRelocatable_V<decltype(Delta::Z0)> &&
                                      TIsTriviallyRelocatable_V<decltype(Delta::Width)> && TIsTriviallyRelocatable_V<decltype(Delta::Depth)> &&
                                      TIsTriviallyRelocatable_V<decltype(Delta::Offsets)>;
    };
} // namespace OloEngine

namespace Kestrel::Construction
{
    // The forest change of a clear-kind record: the parcel height-field samples
    // (z * resolution + x) it clears, ascending. A lift-kind
    // record's is the exact ground cleared at its two stations, bottom first
    // (#2157): a station is smaller than the space between two samples. The forest
    // is cleared where a present record's delta says so.
    struct ForestDelta
    {
        OloEngine::TArray<u32> Samples;
        OloEngine::TArray<Footprint> Areas;
    };

    // A named trail keeps its design on undo. The graph holds the assessed
    // profile while the trail is present. Zero joins create new access points.
    struct TrailDesign
    {
        OloEngine::FString Name;
        OloEngine::FString Advertised;
        OloEngine::TArray<u32> WidthsCm;
        u64 From = 0;
        u64 To = 0;
        u64 FromOwner = 0;
        u64 ToOwner = 0;
        u64 FirstNode = 0;
        u64 FirstSegment = 0;
        u64 Piste = 0;
    };

    // A toboggan run's design (#2185), one entry per point of the footprint: the snow wall
    // on the outside of the curve there, and the waves on the stretch after it. Line and
    // Pieces are how it was laid on the ground, kept so that every ride reads the same run.
    struct RunDesign
    {
        OloEngine::FString Name;
        OloEngine::TArray<u32> WallsCm;
        OloEngine::TArray<u32> WavesCm;
        OloEngine::TArray<FunRuns::Step> Line;
        OloEngine::TArray<FunRuns::Piece> Pieces;
    };

    // Cleared when named trails are added, removed or loaded. Other
    // transactions leave the mask on this renderer at this resolution.
    struct TrailProjection
    {
        u64 Renderer = 0;
        u32 Resolution = 0;
        bool Valley = false; // with the start valley's road (#2209)
        auto operator==(const TrailProjection&) const -> bool = default;
    };

    // The moved ground the terrain entity's own height field carries, for the
    // renderer and physics: the field it was written to, the effects it was
    // written for, and the sample rectangles (x, z, width, depth) it changed.
    struct GroundProjection
    {
        u64 Field = 0;
        u64 Stamp = 0;
        OloEngine::TArray<glm::uvec4> Regions;
    };

    // The cleared ground the terrain entity's own height field carries: the field
    // and the effects it was written for.
    struct ForestProjection
    {
        u64 Field = 0;
        u64 Stamp = 0;
        bool Valley = false; // with the start valley's road (#2209)
        auto operator==(const ForestProjection&) const -> bool = default;
    };

    // One support of a lift-kind record's line (#1741): a station at either end
    // or a tower between them, as the engineering placed it. A tower model's pivot
    // stands at (the line's point at Distance, Ground), faces up the line, and
    // carries the rope at Ground + Height.
    struct LiftSupport
    {
        // Horizontal metres from the bottom station (the line's first point).
        f32 Distance = 0.0f;
        // The ground's world height under it.
        f32 Ground = 0.0f;
        // The rope's height above the ground there.
        f32 Height = 0.0f;
    };

    struct Record
    {
        u64 Id = 0;
        u64 Asset = 0;
        Construction::Kind Kind = Construction::Kind::Building;
        OloEngine::FString Definition;
        Footprint Shape;
        // Grade: the absolute world height the footprint is brought to. Lift: the
        // metres the player raised every tower above its type's lowest (C-03). Trail:
        // kSmoothSections or kStraightSections (KestrelTrailLine.h).
        f32 TargetHeight = 0.0f;
        // Building: the box drawn and published. Other kinds: the ground under
        // the first point, and the footprint's horizontal extent.
        glm::vec3 Center{ 0.0f };
        glm::vec3 Size{ 0.0f };
        i64 Paid = 0;
        u64 Parcel = 0;
        u64 RightHolder = 0;
        // The signature of the ground under the footprint, without this
        // record's own terrain delta, when it was last built.
        u64 Foundation = 0;
        SiteUse Uses;
        // The ground this record moved: a grading's one delta, a building's level
        // pad, a lift's pad under each station, bottom first (#2157). Empty where
        // the ground was level already.
        OloEngine::TArray<TerrainDelta> Terrain;
        // Building, lift: the other records whose moved ground its own pads or
        // towers stand on, ascending. They cannot leave before it.
        OloEngine::TArray<u64> GroundSources;
        ForestDelta Forest;
        TrailDesign Trail;
        RunDesign Run;
        // Lift: the line's stations and towers, bottom first, while it is present.
        OloEngine::TArray<LiftSupport> Supports;
        // Simulated second the record was last built: placed, redone or
        // replaced by a paid modification. Zero while it is undone.
        u64 BuiltAt = 0;
        u64 TestReadyAt = 0;
        u32 Closures = 0;
        Lifecycle Status = Lifecycle::Red;
        bool EverOpened = false;
        bool Present = true;
    };
} // namespace Kestrel::Construction

namespace OloEngine
{
    template<>
    struct TIsTriviallyRelocatable<Kestrel::Construction::ForestDelta>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Kestrel::Construction::ForestDelta::Samples)> &&
                                      TIsTriviallyRelocatable_V<decltype(Kestrel::Construction::ForestDelta::Areas)>;
    };

    template<>
    struct TIsTriviallyRelocatable<Kestrel::Construction::TrailDesign>
    {
        using Design = Kestrel::Construction::TrailDesign;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Design::Name)> &&
                                      TIsTriviallyRelocatable_V<decltype(Design::Advertised)> &&
                                      TIsTriviallyRelocatable_V<decltype(Design::WidthsCm)> &&
                                      TIsTriviallyRelocatable_V<decltype(Design::From)> && TIsTriviallyRelocatable_V<decltype(Design::To)> &&
                                      TIsTriviallyRelocatable_V<decltype(Design::FromOwner)> && TIsTriviallyRelocatable_V<decltype(Design::ToOwner)> &&
                                      TIsTriviallyRelocatable_V<decltype(Design::FirstNode)> && TIsTriviallyRelocatable_V<decltype(Design::FirstSegment)> &&
                                      TIsTriviallyRelocatable_V<decltype(Design::Piste)>;
    };

    template<>
    struct TIsTriviallyRelocatable<Kestrel::Construction::RunDesign>
    {
        using Design = Kestrel::Construction::RunDesign;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Design::Name)> && TIsTriviallyRelocatable_V<decltype(Design::WallsCm)> &&
                                      TIsTriviallyRelocatable_V<decltype(Design::WavesCm)> && TIsTriviallyRelocatable_V<decltype(Design::Line)> &&
                                      TIsTriviallyRelocatable_V<decltype(Design::Pieces)>;
    };

    template<>
    struct TIsTriviallyRelocatable<Kestrel::Construction::Record>
    {
        using Row = Kestrel::Construction::Record;
        static constexpr bool Value =
            TIsTriviallyRelocatable_V<decltype(Row::Id)> && TIsTriviallyRelocatable_V<decltype(Row::Asset)> &&
            TIsTriviallyRelocatable_V<decltype(Row::Kind)> && TIsTriviallyRelocatable_V<decltype(Row::Definition)> &&
            TIsTriviallyRelocatable_V<decltype(Row::Shape)> && TIsTriviallyRelocatable_V<decltype(Row::TargetHeight)> &&
            TIsTriviallyRelocatable_V<decltype(Row::Center)> && TIsTriviallyRelocatable_V<decltype(Row::Size)> &&
            TIsTriviallyRelocatable_V<decltype(Row::Paid)> && TIsTriviallyRelocatable_V<decltype(Row::Parcel)> &&
            TIsTriviallyRelocatable_V<decltype(Row::RightHolder)> && TIsTriviallyRelocatable_V<decltype(Row::Foundation)> &&
            TIsTriviallyRelocatable_V<decltype(Row::Uses)> && TIsTriviallyRelocatable_V<decltype(Row::Terrain)> &&
            TIsTriviallyRelocatable_V<decltype(Row::GroundSources)> &&
            TIsTriviallyRelocatable_V<decltype(Row::Forest)> && TIsTriviallyRelocatable_V<decltype(Row::Trail)> &&
            TIsTriviallyRelocatable_V<decltype(Row::Run)> &&
            TIsTriviallyRelocatable_V<decltype(Row::Supports)> &&
            TIsTriviallyRelocatable_V<decltype(Row::BuiltAt)> &&
            TIsTriviallyRelocatable_V<decltype(Row::TestReadyAt)> && TIsTriviallyRelocatable_V<decltype(Row::Closures)> &&
            TIsTriviallyRelocatable_V<decltype(Row::Status)> && TIsTriviallyRelocatable_V<decltype(Row::EverOpened)> &&
            TIsTriviallyRelocatable_V<decltype(Row::Present)>;
    };
} // namespace OloEngine

namespace Kestrel
{
    // One authored construction site. The slice parcel is the prototype terrain;
    // the site's records and history are runtime state, saved in the module block.
    struct KestrelConstructionComponent
    {
        u64 Parcel = 0; // Terrain entity of the parcel.
        u64 RightHolder = 1;
        u32 OpeningCapital = 0; // Whole currency units, like TestCost and DemolitionCost.
        u32 RefundBasisPoints = 10'000;
        u32 RecoveryBasisPoints = 0;
        u32 TestDurationSeconds = 60;
        u32 TestCost = 10;
        u32 DemolitionCost = 25;

        // Every record of every kind, ascending by Id. Undone ones are kept,
        // not Present, while they are on the redo stack.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Construction::Record> Records;
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<u64> Undo;
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<u64> Redo;
        OLO_SERIALIZE(Skip)
        u64 NextId = 1;
        // Not state: the stamp of the records' current effects (NextEffectStamp).
        OLO_SERIALIZE(Skip)
        u64 EffectStamp = 0;
        OLO_SERIALIZE(Skip)
        u64 Revision = 0;
        OLO_SERIALIZE(Skip)
        u64 PublishedRevision = ~0ull;
        // The piste network revision the history view was published at: a
        // network edit can change which trail undo is possible.
        OLO_SERIALIZE(Skip)
        u64 PublishedNetworkRevision = ~0ull;
        // What the toboggan runs' view was published for (FunRuns::Publish).
        OLO_SERIALIZE(Skip)
        u64 PublishedRuns = ~0ull;
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Construction::RunRatingCache> RunRatings;
        OLO_SERIALIZE(Skip)
        u64 ProjectedRevision = ~0ull;
        OLO_SERIALIZE(Skip)
        Construction::TrailProjection ProjectedTrails;
        OLO_SERIALIZE(Skip)
        Construction::GroundProjection ProjectedGround;
        OLO_SERIALIZE(Skip)
        Construction::ForestProjection ProjectedForest;
        // The authorized terrain identity survives checkpoints. The decoded
        // heightfield cache comes from the current authored terrain source.
        OLO_SERIALIZE(Skip)
        bool GroundInitialized = false;
        OLO_SERIALIZE(Skip)
        std::optional<u64> TerrainFingerprint;
        // Samples a side of that terrain: a saved effect outside it is refused.
        OLO_SERIALIZE(Skip)
        u32 TerrainResolution = 0;
        // Rebasing f32 transforms can lose some authored precision. Keep the
        // exact source and its expected live representation across shifts.
        OLO_SERIALIZE(Skip)
        Construction::ParcelRootPosition TerrainRoot;
        OLO_SERIALIZE(Skip)
        std::shared_ptr<Construction::GroundCache> Ground = Construction::CreateGroundCache();
        // Where people walk in the start valley (Arrival::Prepare): a function of the authored
        // terrain alone, so not state, and shared by copies of the world.
        OLO_SERIALIZE(Skip)
        std::shared_ptr<const Arrival::Valley> Walks;
    };
} // namespace Kestrel
