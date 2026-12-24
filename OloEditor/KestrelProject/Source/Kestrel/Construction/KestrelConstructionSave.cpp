#include "OloEnginePCH.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionShape.h"
#include "Kestrel/Construction/KestrelTrailLine.h"
#include "Kestrel/FunAreas/KestrelFunRunState.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Serialization/ArchiveExtensions.h"

#include <algorithm>
#include <optional>
#include <unordered_set>

namespace Kestrel::Construction
{
    using namespace OloEngine;

    namespace
    {
        // 3: Record::BuiltAt; 4: the prototype footprints left (#1849);
        // 5: generic records with kind, footprint and terrain and forest deltas,
        //    asset ids from the ledger (#1990).
        // 6: engineered supports (#1741).
        // 7: trail design and join identities, including undone trails.
        // 9: a list of terrain deltas and the ground sources of level pads, and the
        //    ground cleared at lift stations; the pinned terrain's resolution (#2157).
        // 10: toboggan runs as laid (#2185).
        constexpr u32 kSaveVersion = 10;
        constexpr u32 kMaxRunSteps = FunRuns::Tuning::kMaxLengthCm / FunRuns::Tuning::kStepCm + 2;
        // A delta's samples: far above any parcel's height field.
        constexpr u32 kMaxDeltaSamples = 1u << 26;
        // Its square stays a sample index.
        constexpr u32 kMaxResolution = 1u << 14;
        // A lift has one per station.
        constexpr u32 kMaxDeltas = 2;
        constexpr u32 kStationAreas = 2;
        // A lift line's supports: one per profile sample at most.
        constexpr u32 kMaxSupports = 1u << 14;
        // Fixed fields (including the piste ID) and length prefixes. A named
        // design has additional fields, bounded separately when read.
        constexpr u32 kMinRecordBytes = 2 * 8 + 1 + 4 + 4 + 4 + 4 + 6 * 4 + 8 + 3 * 8 + 3 * 8 + 4 + 4 + 4 + 4 + 4 + 8 + 8 + 8 + 4 + 3;

        template<typename T, typename Write>
        void SerializeRows(FArchive& ar, TArray<T>& rows, u32 maximum, u32 minimumBytes, Write write)
        {
            if (ar.IsError())
                return;
            u32 count = static_cast<u32>(rows.Num());
            ar << count;
            if (ar.IsLoading())
            {
                // An archive that does not know its size (INDEX_NONE) cannot bound the count.
                if (ar.IsError() || count > maximum || !CountFitsRemainingBytes(ar, static_cast<u64>(count) * minimumBytes))
                {
                    ar.SetError();
                    return;
                }
                rows.SetNum(static_cast<i32>(count));
            }
            for (T& row : rows)
            {
                write(row);
                if (ar.IsError())
                    return;
            }
        }

        void SerializeRecord(FArchive& ar, Record& record)
        {
            auto kind = static_cast<u8>(record.Kind);
            auto status = static_cast<u8>(record.Status);
            auto opened = static_cast<u8>(record.EverOpened);
            auto present = static_cast<u8>(record.Present);
            ar << record.Id << record.Asset << kind << record.Definition;
            SerializeRows(ar, record.Shape.Points, kMaxShapePoints, 8, [&](glm::vec2& point)
                          { ar << point; });
            ar << record.Shape.HalfWidth << record.TargetHeight << record.Center << record.Size << record.Paid;
            ar << record.Parcel << record.RightHolder << record.Foundation;
            ar << record.Uses.Support << record.Uses.TerrainSource << record.Uses.ForestSource;
            SerializeRows(ar, record.Terrain, kMaxDeltas, 5 * 4, [&](TerrainDelta& delta)
                          {
                ar << delta.X0 << delta.Z0 << delta.Width << delta.Depth;
                SerializeRows(ar, delta.Offsets, kMaxDeltaSamples, 4, [&](f32& offset)
                              { ar << offset; }); });
            SerializeRows(ar, record.GroundSources, kMaxRecords, 8, [&](u64& id)
                          { ar << id; });
            SerializeRows(ar, record.Forest.Samples, kMaxDeltaSamples, 4, [&](u32& sample)
                          { ar << sample; });
            SerializeRows(ar, record.Forest.Areas, kStationAreas, 4 + 4 * 8, [&](Footprint& area)
                          { SerializeRows(ar, area.Points, 4, 8, [&](glm::vec2& point)
                                          { ar << point; }); });
            auto& trail = record.Trail;
            ar << trail.Piste;
            if (trail.Piste)
            {
                ar << trail.Name << trail.Advertised << trail.From << trail.To << trail.FromOwner << trail.ToOwner
                   << trail.FirstNode << trail.FirstSegment;
                SerializeRows(ar, trail.WidthsCm, kMaxShapePoints, 4, [&](u32& width)
                              { ar << width; });
            }
            SerializeRows(ar, record.Supports, kMaxSupports, 12, [&](LiftSupport& support)
                          { ar << support.Distance << support.Ground << support.Height; });
            if (kind == static_cast<u8>(Kind::Run))
            {
                auto& run = record.Run;
                ar << run.Name;
                for (auto* heights : { &run.WallsCm, &run.WavesCm })
                    SerializeRows(ar, *heights, kMaxShapePoints, 4, [&](u32& height)
                                  { ar << height; });
                SerializeRows(ar, run.Line, kMaxRunSteps, 12, [&](FunRuns::Step& step)
                              { ar << step.X << step.Z << step.Height; });
                SerializeRows(ar, run.Pieces, FunRuns::kMaxPieces, 6, [&](FunRuns::Piece& piece)
                              {
                    auto shape = static_cast<u8>(piece.Kind);
                    ar << shape << piece.Point << piece.First << piece.Last;
                    if (shape > static_cast<u8>(FunRuns::PieceKind::Waves))
                        ar.SetError();
                    piece.Kind = static_cast<FunRuns::PieceKind>(shape); });
            }
            ar << record.BuiltAt << record.TestReadyAt << record.Closures << status << opened << present;
            if (ar.IsLoading())
            {
                if (kind >= kKindCount || status > static_cast<u8>(Lifecycle::Green) || opened > 1 || present > 1)
                    ar.SetError();
                record.Kind = static_cast<Kind>(kind);
                record.Status = static_cast<Lifecycle>(status);
                record.EverOpened = opened != 0;
                record.Present = present != 0;
            }
        }

        // The definition prefix each kind's records name.
        std::string_view DefinitionPrefix(Kind kind)
        {
            switch (kind)
            {
                case Kind::Building:
                    return "kestrel.building.";
                case Kind::Lift:
                    return "kestrel.lift.";
                case Kind::Trail:
                case Kind::Grade:
                case Kind::Clear:
                    return "kestrel.work.";
                case Kind::Run:
                    return "kestrel.run.";
            }
            return "kestrel.";
        }

        bool ValidTrail(const Record& record)
        {
            const auto& trail = record.Trail;
            if (!trail.Piste)
                return trail.WidthsCm.IsEmpty() && trail.Name.IsEmpty() && trail.Advertised.IsEmpty() &&
                       !trail.From && !trail.To && !trail.FromOwner && !trail.ToOwner && !trail.FirstNode && !trail.FirstSegment;
            if (record.Kind != Kind::Trail || trail.WidthsCm.Num() != record.Shape.Points.Num() || trail.WidthsCm.Num() < 2 ||
                !trail.FirstNode || !trail.FirstSegment || (!trail.From && trail.FromOwner) || (!trail.To && trail.ToOwner) ||
                trail.FromOwner >= record.Id || trail.ToOwner >= record.Id || trail.Name.IsEmpty() || trail.Name.ToView().size() >= 128 ||
                trail.Advertised.IsEmpty() || trail.Advertised.ToView().size() > 128)
                return false;
            u32 widest = 0;
            for (const u32 width : trail.WidthsCm)
            {
                if (!width || width > 20'000)
                    return false;
                widest = std::max(widest, width);
            }
            return Math::BitwiseEqual(record.Shape.HalfWidth, static_cast<f32>(widest) / 200.0f);
        }

        bool ValidRun(const Record& record)
        {
            const auto& run = record.Run;
            if (record.Kind != Kind::Run)
                return run.Name.IsEmpty() && run.WallsCm.IsEmpty() && run.WavesCm.IsEmpty() && run.Line.IsEmpty() && run.Pieces.IsEmpty();
            const i32 points = record.Shape.Points.Num();
            if (points < 2 || run.WallsCm.Num() != points || run.WavesCm.Num() != points || run.Line.Num() < 2 || run.Name.IsEmpty() ||
                run.Name.ToView().size() >= 128 || !Math::BitwiseEqual(record.Shape.HalfWidth, FunRuns::Tuning::kCorridorHalfWidth))
                return false;
            for (const auto* heights : { &run.WallsCm, &run.WavesCm })
            {
                if (std::ranges::any_of(*heights, [](u32 height)
                                        { return height > 1'000; }))
                    return false;
            }
            i32 last = 0;
            for (const auto& piece : run.Pieces)
            {
                if (piece.Point >= points || piece.First < last || piece.Last < piece.First || piece.Last >= run.Line.Num())
                    return false;
                last = piece.First;
            }
            return true;
        }

        // A record's footprint and effects are ones the commands could have made.
        // `resolution`: samples a side of the terrain the world is pinned to.
        bool ValidShapeAndEffects(const Record& record, u32 resolution)
        {
            Footprint shape = record.Shape;
            if (!Shape::Normalize(shape).empty() || shape.Points.Num() != record.Shape.Points.Num() || !ValidTrail(record) || !ValidRun(record))
                return false;
            for (i32 i = 0; i < shape.Points.Num(); ++i)
            {
                if (!Math::BitwiseEqual(shape.Points[i], record.Shape.Points[i]))
                    return false; // stored in normalised order
            }
            const bool corridor = record.Shape.IsCorridor();
            if ((record.Kind == Kind::Building && (corridor || record.Shape.Points.Num() != 4)) ||
                ((record.Kind == Kind::Lift || record.Kind == Kind::Trail || record.Kind == Kind::Run) && !corridor) || !std::isfinite(record.TargetHeight) ||
                (record.Kind != Kind::Grade && record.Kind != Kind::Lift && !Math::BitwiseEqual(record.TargetHeight, 0.0f) &&
                 !(record.Kind == Kind::Trail && record.Trail.Piste && Math::BitwiseEqual(record.TargetHeight, kSmoothSections))) ||
                (record.Kind == Kind::Lift && (record.TargetHeight < 0.0f || record.TargetHeight > LiftLine::kMaxClearanceMargin)))
                return false;
            // A present lift carries its stations and towers, bottom first, the
            // first at the bottom station; nothing else carries supports.
            if (record.Present && record.Kind == Kind::Lift)
            {
                if (record.Supports.Num() < 2 || !Math::BitwiseEqual(record.Supports[0].Distance, 0.0f))
                    return false;
                for (i32 i = 0; i < record.Supports.Num(); ++i)
                {
                    const LiftSupport& support = record.Supports[i];
                    if (!std::isfinite(support.Distance) || !std::isfinite(support.Ground) || !std::isfinite(support.Height) || support.Height <= 0.0f ||
                        (i > 0 && support.Distance <= record.Supports[i - 1].Distance))
                        return false;
                }
            }
            else if (!record.Supports.IsEmpty())
                return false;
            for (const TerrainDelta& terrain : record.Terrain)
            {
                const u64 cells = static_cast<u64>(terrain.Width) * terrain.Depth;
                if (terrain.Offsets.IsEmpty() || cells != static_cast<u64>(terrain.Offsets.Num()) ||
                    static_cast<u64>(terrain.X0) + terrain.Width > resolution || static_cast<u64>(terrain.Z0) + terrain.Depth > resolution)
                    return false;
                for (const f32 offset : terrain.Offsets)
                {
                    if (!std::isfinite(offset))
                        return false;
                }
            }
            if (!std::is_sorted(record.GroundSources.begin(), record.GroundSources.end()) ||
                std::adjacent_find(record.GroundSources.begin(), record.GroundSources.end()) != record.GroundSources.end())
                return false;
            if (!record.Forest.Samples.IsEmpty() && record.Forest.Samples.Last() >= static_cast<u64>(resolution) * resolution)
                return false;
            if (!std::is_sorted(record.Forest.Samples.begin(), record.Forest.Samples.end()) ||
                std::adjacent_find(record.Forest.Samples.begin(), record.Forest.Samples.end()) != record.Forest.Samples.end())
                return false;
            // A present lift clears one rectangle at each station, and nothing else does.
            if (record.Forest.Areas.Num() != (record.Present && record.Kind == Kind::Lift ? static_cast<i32>(kStationAreas) : 0))
                return false;
            for (const Footprint& area : record.Forest.Areas)
            {
                Footprint normal = area;
                if (area.Points.Num() != 4 || !Shape::Normalize(normal).empty() ||
                    !std::ranges::equal(area.Points, normal.Points, [](glm::vec2 a, glm::vec2 b)
                                        { return Math::BitwiseEqual(a, b); }))
                    return false;
            }
            // A present grade carries one terrain delta and a present clear a forest
            // delta. A present building levels at most one pad and a lift two; either
            // may have found its ground level. An undone record carries no effect, only
            // whose ground it stood on.
            const i32 pads = !record.Present ? 0 : record.Kind == Kind::Building ? 1
                                               : record.Kind == Kind::Lift       ? 2
                                                                                 : 0;
            const bool grading = record.Present && record.Kind == Kind::Grade;
            const bool terrain = grading ? record.Terrain.Num() == 1 : record.Terrain.Num() <= pads;
            const bool stands = record.Kind == Kind::Building || record.Kind == Kind::Lift;
            return terrain && (stands || record.GroundSources.IsEmpty()) &&
                   !record.Forest.Samples.IsEmpty() == (record.Present && record.Kind == Kind::Clear);
        }

        bool ValidHistory(const KestrelConstructionComponent& site)
        {
            if (!site.NextId || !site.TestDurationSeconds || site.RefundBasisPoints > 10'000 || site.RecoveryBasisPoints > 10'000)
                return false;
            if (static_cast<u32>(site.Records.Num()) > kMaxRecords || static_cast<u32>(site.Undo.Num()) > kMaxRecords ||
                static_cast<u32>(site.Redo.Num()) > kMaxRecords)
                return false;

            std::unordered_set<u64> undo(site.Undo.begin(), site.Undo.end());
            std::unordered_set<u64> redo(site.Redo.begin(), site.Redo.end());
            if (undo.size() != static_cast<sizet>(site.Undo.Num()) || redo.size() != static_cast<sizet>(site.Redo.Num()))
                return false;
            std::unordered_set<u64> active;
            std::unordered_set<u64> assets;
            const auto kindOf = [&](u64 id) -> std::optional<Kind>
            {
                const auto it = std::lower_bound(site.Records.begin(), site.Records.end(), id, [](const Record& row, u64 key)
                                                 { return row.Id < key; });
                return it != site.Records.end() && it->Id == id ? std::optional(it->Kind) : std::nullopt;
            };
            const auto sourcesAvailable = [&](const Record& row)
            {
                const auto& uses = row.Uses;
                const auto exists = [&](u64 id)
                { return id == 0 || active.contains(id); };
                return exists(uses.Support) && exists(uses.TerrainSource) && exists(uses.ForestSource) &&
                       exists(row.Trail.FromOwner) && exists(row.Trail.ToOwner) && std::ranges::all_of(row.GroundSources, exists);
            };
            u64 last = 0;
            for (const Record& record : site.Records)
            {
                if (record.Id <= last || record.Id >= site.NextId || record.Parcel == 0 || record.Paid < 0 ||
                    !record.Definition.ToView().starts_with(DefinitionPrefix(record.Kind)) || !Math::IsFinite(record.Center) ||
                    !Math::IsFinite(record.Size) || glm::any(glm::lessThan(record.Size, glm::vec3(0.0f))) ||
                    (record.Kind == Kind::Building && glm::any(glm::lessThanEqual(record.Size, glm::vec3(0.0f)))) ||
                    (record.Closures & ~kClosureMask) || record.Status > Lifecycle::Green ||
                    (record.Status == Lifecycle::Green && !record.EverOpened) ||
                    (record.Kind == Kind::Trail && record.Status == Lifecycle::Yellow) ||
                    (record.Status == Lifecycle::Yellow) != (record.TestReadyAt != 0) || !ValidShapeAndEffects(record, site.TerrainResolution))
                    return false;
                last = record.Id;
                const auto older = [last](u64 id)
                { return id < last; };
                if (!older(record.Uses.Support) || !older(record.Uses.TerrainSource) || !older(record.Uses.ForestSource) ||
                    !std::ranges::all_of(record.GroundSources, [&](u64 id)
                                         { return id && older(id); }))
                    return false;
                if ((record.Uses.TerrainSource && kindOf(record.Uses.TerrainSource) != Kind::Grade) ||
                    (record.Uses.ForestSource && kindOf(record.Uses.ForestSource) != Kind::Clear))
                    return false;
                if (record.Present)
                {
                    if (!sourcesAvailable(record) || undo.erase(record.Id) != 1 || (record.Paid > 0) != (record.Asset != 0))
                        return false;
                    if (record.Asset && !assets.insert(record.Asset).second)
                        return false;
                    active.insert(record.Id);
                }
                else if (redo.erase(record.Id) != 1 || record.Asset || record.BuiltAt || record.EverOpened || record.Closures ||
                         record.Status != Lifecycle::Red)
                    return false;
            }
            if (!undo.empty() || !redo.empty())
                return false;

            // Redo pops from the end. Each step must have its sources in the
            // live world or among the steps that would replay before it.
            for (auto step = site.Redo.rbegin(); step != site.Redo.rend(); ++step)
            {
                const auto record = std::lower_bound(site.Records.begin(), site.Records.end(), *step,
                                                     [](const Record& row, u64 id)
                                                     { return row.Id < id; });
                if (record == site.Records.end() || record->Id != *step || !sourcesAvailable(*record))
                    return false;
                active.insert(*step);
            }
            return true;
        }

        void DigestVector(CanonicalHasher& hasher, glm::vec3 v)
        {
            hasher.WriteF32(v.x);
            hasher.WriteF32(v.y);
            hasher.WriteF32(v.z);
        }
    } // namespace

    void SerializeSave(FArchive& ar, KestrelConstructionComponent& site)
    {
        if (ar.IsSaving() && !ValidHistory(site))
        {
            OLO_ERROR("[Kestrel.Construction] Invalid construction settings, records or history. Checkpoint capture refused.");
            ar.SetError();
            return;
        }
        u32 version = kSaveVersion;
        ar << version;
        if (ar.IsLoading() && version != kSaveVersion)
        {
            OLO_ERROR("[Kestrel.Construction] Unsupported save format {} (expected {}). This build does not read older construction "
                      "saves: load a save made by this build, or start a new game.",
                      version, kSaveVersion);
            ar.SetError();
            return;
        }
        ar << site.Parcel << site.RightHolder << site.OpeningCapital << site.RefundBasisPoints << site.RecoveryBasisPoints;
        ar << site.TestDurationSeconds << site.TestCost << site.DemolitionCost << site.NextId;
        bool hasTerrain = site.TerrainFingerprint.has_value();
        u64 terrain = site.TerrainFingerprint.value_or(0);
        ar << site.GroundInitialized << hasTerrain;
        if (hasTerrain)
            ar << terrain << site.TerrainResolution << site.TerrainRoot.Authored << site.TerrainRoot.Rebased;
        if (ar.IsLoading())
        {
            if (hasTerrain && (!site.GroundInitialized || !site.TerrainResolution || site.TerrainResolution > kMaxResolution || !Math::IsFinite(site.TerrainRoot.Authored) || !Math::IsFinite(site.TerrainRoot.Rebased)))
                ar.SetError();
            site.TerrainFingerprint = hasTerrain ? std::optional(terrain) : std::nullopt;
        }
        SerializeRows(ar, site.Records, kMaxRecords, kMinRecordBytes, [&](Record& record)
                      { SerializeRecord(ar, record); });
        SerializeRows(ar, site.Undo, kMaxRecords, 8, [&](u64& id)
                      { ar << id; });
        SerializeRows(ar, site.Redo, kMaxRecords, 8, [&](u64& id)
                      { ar << id; });
        if (ar.IsLoading())
        {
            if (ar.IsError() || !ValidHistory(site))
            {
                OLO_ERROR("[Kestrel.Construction] The save has invalid construction records or history.");
                ar.SetError();
                return;
            }
            site.PublishedRevision = ~0ull;
            site.PublishedNetworkRevision = ~0ull;
            site.PublishedRuns = ~0ull;
            site.RunRatings.Reset();
            site.ProjectedRevision = ~0ull;
            site.ProjectedTrails = {};
            // New records: every cache keyed on the revision or the effects rebuilds.
            ++site.Revision;
            site.EffectStamp = NextEffectStamp();
        }
    }

    void Digest(const Scene& scene, CanonicalHasher& hasher)
    {
        const auto* site = Find(scene);
        hasher.WriteBool(site != nullptr);
        if (!site)
            return;
        hasher.WriteU64(site->Parcel);
        hasher.WriteBool(site->GroundInitialized);
        hasher.WriteBool(site->TerrainFingerprint.has_value());
        if (site->TerrainFingerprint)
            hasher.WriteU64(*site->TerrainFingerprint);
        hasher.WriteU64(site->RightHolder);
        hasher.WriteU32(site->OpeningCapital);
        hasher.WriteU32(site->RefundBasisPoints);
        hasher.WriteU32(site->RecoveryBasisPoints);
        hasher.WriteU32(site->TestDurationSeconds);
        hasher.WriteU32(site->TestCost);
        hasher.WriteU32(site->DemolitionCost);
        hasher.WriteU64(site->NextId);
        hasher.WriteU32(static_cast<u32>(site->Records.Num()));
        for (const Record& record : site->Records)
        {
            hasher.WriteU64(record.Id);
            hasher.WriteU64(record.Asset);
            hasher.WriteU8(static_cast<u8>(record.Kind));
            hasher.WriteString(record.Definition.ToView());
            hasher.WriteU32(static_cast<u32>(record.Shape.Points.Num()));
            for (const glm::vec2 point : record.Shape.Points)
            {
                hasher.WriteF32(point.x);
                hasher.WriteF32(point.y);
            }
            hasher.WriteF32(record.Shape.HalfWidth);
            hasher.WriteF32(record.TargetHeight);
            DigestVector(hasher, record.Center);
            DigestVector(hasher, record.Size);
            hasher.WriteI64(record.Paid);
            hasher.WriteU64(record.Parcel);
            hasher.WriteU64(record.RightHolder);
            hasher.WriteU64(record.Foundation);
            hasher.WriteU64(record.Uses.Support);
            hasher.WriteU64(record.Uses.TerrainSource);
            hasher.WriteU64(record.Uses.ForestSource);
            hasher.WriteU32(static_cast<u32>(record.Terrain.Num()));
            for (const TerrainDelta& delta : record.Terrain)
            {
                hasher.WriteU32(delta.X0);
                hasher.WriteU32(delta.Z0);
                hasher.WriteU32(delta.Width);
                hasher.WriteU32(delta.Depth);
                hasher.WriteU32(static_cast<u32>(delta.Offsets.Num()));
                for (const f32 offset : delta.Offsets)
                    hasher.WriteF32(offset);
            }
            hasher.WriteU32(static_cast<u32>(record.GroundSources.Num()));
            for (const u64 id : record.GroundSources)
                hasher.WriteU64(id);
            hasher.WriteU32(static_cast<u32>(record.Forest.Samples.Num()));
            for (const u32 sample : record.Forest.Samples)
                hasher.WriteU32(sample);
            hasher.WriteU32(static_cast<u32>(record.Forest.Areas.Num()));
            for (const Footprint& area : record.Forest.Areas)
            {
                hasher.WriteU32(static_cast<u32>(area.Points.Num()));
                for (const glm::vec2 point : area.Points)
                {
                    hasher.WriteF32(point.x);
                    hasher.WriteF32(point.y);
                }
            }
            const auto& trail = record.Trail;
            hasher.WriteU64(trail.Piste);
            if (trail.Piste)
            {
                hasher.WriteString(trail.Name.ToView());
                hasher.WriteString(trail.Advertised.ToView());
                hasher.WriteU64(trail.From);
                hasher.WriteU64(trail.To);
                hasher.WriteU64(trail.FromOwner);
                hasher.WriteU64(trail.ToOwner);
                hasher.WriteU64(trail.FirstNode);
                hasher.WriteU64(trail.FirstSegment);
                hasher.WriteU32(static_cast<u32>(trail.WidthsCm.Num()));
                for (u32 width : trail.WidthsCm)
                    hasher.WriteU32(width);
            }
            if (record.Kind == Kind::Run)
            {
                const auto& run = record.Run;
                hasher.WriteString(run.Name.ToView());
                for (const auto* heights : { &run.WallsCm, &run.WavesCm })
                {
                    hasher.WriteU32(static_cast<u32>(heights->Num()));
                    for (const u32 height : *heights)
                        hasher.WriteU32(height);
                }
                hasher.WriteU32(static_cast<u32>(run.Line.Num()));
                for (const auto& step : run.Line)
                {
                    hasher.WriteI32(step.X);
                    hasher.WriteI32(step.Z);
                    hasher.WriteI32(step.Height);
                }
                hasher.WriteU32(static_cast<u32>(run.Pieces.Num()));
                for (const auto& piece : run.Pieces)
                {
                    hasher.WriteU8(static_cast<u8>(piece.Kind));
                    hasher.WriteU8(piece.Point);
                    hasher.WriteU32(piece.First);
                    hasher.WriteU32(piece.Last);
                }
            }
            hasher.WriteU32(static_cast<u32>(record.Supports.Num()));
            for (const LiftSupport& support : record.Supports)
            {
                hasher.WriteF32(support.Distance);
                hasher.WriteF32(support.Ground);
                hasher.WriteF32(support.Height);
            }
            hasher.WriteU64(record.BuiltAt);
            hasher.WriteU64(record.TestReadyAt);
            hasher.WriteU32(record.Closures);
            hasher.WriteU8(static_cast<u8>(record.Status));
            hasher.WriteBool(record.EverOpened);
            hasher.WriteBool(record.Present);
        }
        for (const auto* history : { &site->Undo, &site->Redo })
        {
            hasher.WriteU32(static_cast<u32>(history->Num()));
            for (u64 id : *history)
                hasher.WriteU64(id);
        }
    }
} // namespace Kestrel::Construction
