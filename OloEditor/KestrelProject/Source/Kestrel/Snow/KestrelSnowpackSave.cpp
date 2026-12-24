#include "OloEnginePCH.h"

#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowOperations.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Serialization/ArchiveExtensions.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace Kestrel::Snow
{
    using namespace OloEngine;

    namespace
    {
        constexpr u32 kBlockVersion = 4;

        void SerializeOperations(FArchive& ar, Field& field)
        {
            i32 count = field.Operations.Num();
            ar << count;
            constexpr u64 bytesPerRow = 4 * sizeof(u64) + 8 * sizeof(u32);
            if (ar.IsError() || count < 0 || count > (1 << 20) ||
                (ar.IsLoading() && !CountFitsRemainingBytes(ar, static_cast<u64>(count) * bytesPerRow)))
            {
                ar.SetError();
                return;
            }
            u64 previous = 0;
            for (i32 i = 0; i < count; ++i)
            {
                Operation op = ar.IsLoading() ? Operation{} : field.Operations[i];
                auto kind = static_cast<u32>(op.Kind);
                auto priority = static_cast<u32>(op.Order);
                auto result = static_cast<u32>(op.Result);
                auto cover = static_cast<u32>(op.Cover);
                ar << op.Id << op.Asset << kind << priority << result << op.Water << op.Units << op.WetTenths << op.Cost << cover << op.SnowMm << op.OpensInDays;
                op.Kind = static_cast<Service>(kind);
                op.Order = static_cast<Priority>(priority);
                op.Result = static_cast<Outcome>(result);
                op.Cover = static_cast<RunCover>(cover);
                // Station bounds [-470, 440] °C, half a station span of altitude
                // extrapolation, up to 85 °C hourly variation and local cooling.
                constexpr i32 maxWetTenths = 11'000;
                if (ar.IsError() || op.Id <= previous || op.Kind == Service::None || op.Kind > Service::TobogganRun ||
                    op.Order > Priority::First || (op.Kind != Service::Piste && op.Kind != Service::TobogganRun && op.Order != Priority::Normal) ||
                    op.Result > Outcome::Deep || op.Water > (op.Kind == Service::Reservoir ? kTankMg : 0) ||
                    op.Units < 0 || op.Units > kResolution * kResolution || op.WetTenths < -maxWetTenths || op.WetTenths > maxWetTenths ||
                    op.Cost < 0 || op.Cost > 100LL * kResolution * kResolution ||
                    op.Cover > RunCover::Thin || (op.Kind != Service::Piste && op.Cover != RunCover::Unmeasured) || op.SnowMm < 0 ||
                    (op.Cover == RunCover::Unmeasured && op.SnowMm != 0) || op.OpensInDays < 0 || op.OpensInDays > 366 ||
                    (op.Cover != RunCover::Thin && op.OpensInDays != 0))
                {
                    ar.SetError();
                    return;
                }
                previous = op.Id;
                if (ar.IsLoading())
                    field.Operations.Add(op);
            }
        }

        void SerializeHistory(FArchive& ar, Field& field)
        {
            ar << field.Hours;
            // Even a completely saturated sector plus an extreme hourly
            // input drains less than 2^32 integrated units in an hour.
            constexpr u64 maxHourlyDrainage = std::numeric_limits<u32>::max();
            if (ar.IsError() || field.Hours > std::numeric_limits<u64>::max() / maxHourlyDrainage)
            {
                ar.SetError();
                return;
            }
            for (auto& water : field.Drainage)
            {
                ar << water;
                if (ar.IsError() || water > field.Hours * maxHourlyDrainage)
                {
                    ar.SetError();
                    return;
                }
            }
            const auto rows = static_cast<i32>(std::min<u64>(field.Hours, kHistoryHours));
            if (ar.IsLoading())
            {
                field.WindHistory.Reserve(kSectors * kHistoryHours);
                field.WindHistory.SetNum(rows * kSectors);
            }
            if (field.WindHistory.Num() != rows * kSectors)
            {
                ar.SetError();
                return;
            }
            for (i32 row = 0; row < rows; ++row)
            {
                u64 incoming = 0;
                u64 outgoing = 0;
                for (i32 sector = 0; sector < kSectors; ++sector)
                {
                    auto& load = field.WindHistory[row * kSectors + sector];
                    ar << load.Incoming << load.Outgoing;
                    constexpr u32 bound = Snowpack::kMaxMass * Snowpack::Grid::kChildren;
                    if (ar.IsError() || load.Incoming > bound || load.Outgoing > bound)
                    {
                        ar.SetError();
                        return;
                    }
                    incoming += load.Incoming;
                    outgoing += load.Outgoing;
                }
                if (incoming != outgoing)
                {
                    ar.SetError();
                    return;
                }
            }
        }

        // The split sequence determines both the cell count and the order of
        // their addresses. No second, potentially contradictory geometry.
        void SerializeField(FArchive& ar, Field& field)
        {
            i32 count = field.Splits.Num();
            ar << count;
            if (ar.IsError() || count < 0 || count > field.Grid.TileCount())
            {
                ar.SetError();
                return;
            }
            for (i32 i = 0; i < count; ++i)
            {
                i32 tile = ar.IsLoading() ? 0 : field.Splits[i];
                ar << tile;
                if (ar.IsError() || (ar.IsLoading() && !field.Refine(tile)))
                {
                    ar.SetError();
                    return;
                }
            }

            for (i32 i = 0, size = field.Grid.Size(); i < size; ++i)
            {
                auto& snow = field.Grid[i].Snow;
                ar << snow.Fresh << snow.Old << snow.Liquid << snow.Crust << snow.FreshDensity << snow.OldDensity
                   << snow.Temperature << snow.DryHours << field.Wear[i];
                if (ar.IsError() || !snow.IsValid() || field.Wear[i] < 0 || field.Wear[i] > kMaxWear)
                {
                    ar.SetError();
                    return;
                }
            }
            SerializeOperations(ar, field);
            if (!ar.IsError())
                SerializeHistory(ar, field);
        }

        void SerializeSave(FArchive& ar, KestrelSnowpackComponent& component)
        {
            u32 version = kBlockVersion;
            ar << version;
            if (ar.IsError() || version != kBlockVersion)
            {
                OLO_ERROR("[Kestrel.Snowpack] Cannot load snowpack format {}. This build requires {}. Load a compatible save or start a new game.", version, kBlockVersion);
                ar.SetError();
                return;
            }
            if (!ar.IsLoading())
            {
                SerializeField(ar, component.Mountain);
                return;
            }
            Field restored;
            SerializeField(ar, restored);
            if (!ar.IsError())
            {
                restored.Revision = component.Mountain.Revision + 1;
                component.Mountain = std::move(restored);
            }
        }
    } // namespace

    void Digest(const Scene& scene, CanonicalHasher& hash)
    {
        const auto* field = Find(scene);
        hash.WriteU8(field ? 1 : 0);
        if (!field)
            return;
        hash.WriteI32(field->Splits.Num());
        for (const i32 tile : field->Splits)
            hash.WriteI32(tile);
        for (i32 i = 0, size = field->Grid.Size(); i < size; ++i)
        {
            const auto& snow = field->Grid[i].Snow;
            hash.WriteI32(snow.Fresh);
            hash.WriteI32(snow.Old);
            hash.WriteI32(snow.Liquid);
            hash.WriteI32(snow.Crust);
            hash.WriteI32(snow.FreshDensity);
            hash.WriteI32(snow.OldDensity);
            hash.WriteI32(snow.Temperature);
            hash.WriteI32(snow.DryHours);
            hash.WriteI32(field->Wear[i]);
        }
        hash.WriteI32(field->Operations.Num());
        for (const auto& op : field->Operations)
        {
            hash.WriteU64(op.Id);
            hash.WriteU64(op.Asset);
            hash.WriteU32(static_cast<u32>(op.Kind));
            hash.WriteU32(static_cast<u32>(op.Order));
            hash.WriteU32(static_cast<u32>(op.Result));
            hash.WriteU64(op.Water);
            hash.WriteI32(op.Units);
            hash.WriteI32(op.WetTenths);
            hash.WriteI64(op.Cost);
            hash.WriteU32(static_cast<u32>(op.Cover));
            hash.WriteI32(op.SnowMm);
            hash.WriteI32(op.OpensInDays);
        }
        hash.WriteU64(field->Hours);
        for (const auto water : field->Drainage)
            hash.WriteU64(water);
        for (const auto& load : field->WindHistory)
        {
            hash.WriteU32(load.Incoming);
            hash.WriteU32(load.Outgoing);
        }
    }

    void Register(GameModuleRegistry& registry)
    {
        RegisterOperations(registry);
        registry.SetSaveGameSerializer<KestrelSnowpackComponent>(&SerializeSave);
    }
} // namespace Kestrel::Snow
