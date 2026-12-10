#include "OloEnginePCH.h"

#include "Kestrel/Construction/KestrelConstruction.h"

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
        constexpr u32 kSaveVersion = 3; // 3: Building::BuiltAt
        constexpr u32 kMaxRecords = 1u << 20;
        // Fixed-width fields, plus the minimum FString length prefix.
        constexpr u32 kMinBuildingBytes = 2 * 8 + 4 + 6 * 4 + 8 + 3 * 8 + 3 * 8 + 8 + 8 + 4 + 3;

        template<typename T, typename Write>
        void SerializeRows(FArchive& ar, TArray<T>& rows, u32 minimumBytes, Write write)
        {
            if (ar.IsError())
                return;
            u32 count = static_cast<u32>(rows.Num());
            ar << count;
            if (ar.IsLoading())
            {
                const i64 left = ar.TotalSize() - ar.Tell();
                if (ar.IsError() || count > kMaxRecords || left < static_cast<i64>(count) * minimumBytes)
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

        void SerializeBuilding(FArchive& ar, Building& building)
        {
            auto status = static_cast<u8>(building.Status);
            auto opened = static_cast<u8>(building.EverOpened);
            auto present = static_cast<u8>(building.Present);
            ar << building.Id << building.Asset << building.Definition << building.Center << building.Size << building.Paid;
            ar << building.Parcel << building.RightHolder << building.Foundation;
            ar << building.Uses.Support << building.Uses.TerrainSource << building.Uses.ForestSource;
            ar << building.BuiltAt << building.TestReadyAt << building.Closures << status << opened << present;
            if (ar.IsLoading())
            {
                if (status > static_cast<u8>(Lifecycle::Green) || opened > 1 || present > 1)
                    ar.SetError();
                building.Status = static_cast<Lifecycle>(status);
                building.EverOpened = opened != 0;
                building.Present = present != 0;
            }
        }

        bool ValidHistory(const KestrelConstructionComponent& site)
        {
            if (!site.NextId || site.NextAsset < kFirstAsset || !site.TestDurationSeconds ||
                site.RefundBasisPoints > 10'000 || site.RecoveryBasisPoints > 10'000)
                return false;
            if (static_cast<u32>(site.Existing.Num()) > kMaxRecords || static_cast<u32>(site.Buildings.Num()) > kMaxRecords ||
                static_cast<u32>(site.Undo.Num()) > kMaxRecords || static_cast<u32>(site.Redo.Num()) > kMaxRecords)
                return false;

            u64 lastFootprint = 0;
            for (const ExistingFootprint& obstacle : site.Existing)
            {
                if (obstacle.EntityId <= lastFootprint || !Math::IsFinite(obstacle.Center) || !Math::IsFinite(obstacle.Size) ||
                    glm::any(glm::lessThanEqual(obstacle.Size, glm::vec3(0.0f))))
                    return false;
                lastFootprint = obstacle.EntityId;
            }

            std::unordered_set<u64> undo(site.Undo.begin(), site.Undo.end());
            std::unordered_set<u64> redo(site.Redo.begin(), site.Redo.end());
            if (undo.size() != static_cast<sizet>(site.Undo.Num()) || redo.size() != static_cast<sizet>(site.Redo.Num()))
                return false;
            std::unordered_set<u64> active;
            std::unordered_set<u64> assets;
            const auto sourcesAvailable = [&](const SiteUse& uses)
            {
                const auto exists = [&](u64 id)
                { return id == 0 || active.contains(id); };
                return exists(uses.Support) && exists(uses.TerrainSource) && exists(uses.ForestSource);
            };
            u64 last = 0;
            for (const Building& building : site.Buildings)
            {
                if (building.Id <= last || building.Id >= site.NextId || building.Parcel == 0 || building.Paid < 0 ||
                    !building.Definition.ToView().starts_with("kestrel.building.") || !Math::IsFinite(building.Center) ||
                    !Math::IsFinite(building.Size) || glm::any(glm::lessThanEqual(building.Size, glm::vec3(0.0f))) ||
                    (building.Closures & ~kClosureMask) || building.Status > Lifecycle::Green ||
                    (building.Status == Lifecycle::Green && !building.EverOpened) ||
                    (building.Status == Lifecycle::Yellow) != (building.TestReadyAt != 0))
                    return false;
                last = building.Id;
                const auto older = [last](u64 id)
                { return id < last; };
                if (!older(building.Uses.Support) || !older(building.Uses.TerrainSource) || !older(building.Uses.ForestSource))
                    return false;
                if (building.Present)
                {
                    if (!sourcesAvailable(building.Uses) || undo.erase(building.Id) != 1 || (building.Paid > 0) != (building.Asset != 0))
                        return false;
                    if (building.Asset && (building.Asset < kFirstAsset || building.Asset >= site.NextAsset || !assets.insert(building.Asset).second))
                        return false;
                    active.insert(building.Id);
                }
                else if (redo.erase(building.Id) != 1 || building.Asset || building.BuiltAt || building.EverOpened || building.Closures ||
                         building.Status != Lifecycle::Red)
                    return false;
            }
            if (!undo.empty() || !redo.empty())
                return false;

            // Redo pops from the end. Each step must have its sources in the
            // live world or among the steps that would replay before it.
            for (auto step = site.Redo.rbegin(); step != site.Redo.rend(); ++step)
            {
                const auto building = std::lower_bound(site.Buildings.begin(), site.Buildings.end(), *step,
                                                       [](const Building& row, u64 id)
                                                       { return row.Id < id; });
                if (building == site.Buildings.end() || building->Id != *step || !sourcesAvailable(building->Uses))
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
            OLO_ERROR("[Kestrel.Construction] Unsupported save format {} (expected {}).", version, kSaveVersion);
            ar.SetError();
            return;
        }
        ar << site.Parcel << site.RightHolder << site.OpeningCapital << site.RefundBasisPoints << site.RecoveryBasisPoints;
        ar << site.TestDurationSeconds << site.TestCost << site.DemolitionCost << site.NextId << site.NextAsset;
        bool hasTerrain = site.TerrainFingerprint.has_value();
        u64 terrain = site.TerrainFingerprint.value_or(0);
        ar << site.GroundInitialized << hasTerrain;
        if (hasTerrain)
            ar << terrain << site.TerrainRoot.Authored << site.TerrainRoot.Rebased;
        if (ar.IsLoading())
        {
            if (hasTerrain && (!site.GroundInitialized || !Math::IsFinite(site.TerrainRoot.Authored) || !Math::IsFinite(site.TerrainRoot.Rebased)))
                ar.SetError();
            site.TerrainFingerprint = hasTerrain ? std::optional(terrain) : std::nullopt;
        }
        SerializeRows(ar, site.Existing, 8 + 6 * 4, [&](ExistingFootprint& obstacle)
                      { ar << obstacle.EntityId << obstacle.Center << obstacle.Size; });
        SerializeRows(ar, site.Buildings, kMinBuildingBytes, [&](Building& building)
                      { SerializeBuilding(ar, building); });
        SerializeRows(ar, site.Undo, 8, [&](u64& id)
                      { ar << id; });
        SerializeRows(ar, site.Redo, 8, [&](u64& id)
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
            site.ProjectedRevision = ~0ull;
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
        hasher.WriteU64(site->NextAsset);
        hasher.WriteU32(static_cast<u32>(site->Existing.Num()));
        for (const ExistingFootprint& obstacle : site->Existing)
        {
            hasher.WriteU64(obstacle.EntityId);
            DigestVector(hasher, obstacle.Center);
            DigestVector(hasher, obstacle.Size);
        }
        hasher.WriteU32(static_cast<u32>(site->Buildings.Num()));
        for (const Building& building : site->Buildings)
        {
            hasher.WriteU64(building.Id);
            hasher.WriteU64(building.Asset);
            hasher.WriteString(building.Definition.ToView());
            DigestVector(hasher, building.Center);
            DigestVector(hasher, building.Size);
            hasher.WriteI64(building.Paid);
            hasher.WriteU64(building.Parcel);
            hasher.WriteU64(building.RightHolder);
            hasher.WriteU64(building.Foundation);
            hasher.WriteU64(building.Uses.Support);
            hasher.WriteU64(building.Uses.TerrainSource);
            hasher.WriteU64(building.Uses.ForestSource);
            hasher.WriteU64(building.BuiltAt);
            hasher.WriteU64(building.TestReadyAt);
            hasher.WriteU32(building.Closures);
            hasher.WriteU8(static_cast<u8>(building.Status));
            hasher.WriteBool(building.EverOpened);
            hasher.WriteBool(building.Present);
        }
        for (const auto* history : { &site->Undo, &site->Redo })
        {
            hasher.WriteU32(static_cast<u32>(history->Num()));
            for (u64 id : *history)
                hasher.WriteU64(id);
        }
    }
} // namespace Kestrel::Construction
