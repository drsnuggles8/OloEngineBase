#include "OloEnginePCH.h"

#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Serialization/Archive.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace Kestrel::Snow
{
    using namespace OloEngine;

    namespace
    {
        constexpr u32 kBlockVersion = 2;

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
        registry.SetSaveGameSerializer<KestrelSnowpackComponent>(&SerializeSave);
    }
} // namespace Kestrel::Snow
