#pragma once

#include "OloEngine/Atmosphere/Climate.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Scene/ComponentReflection.h"
#include "OloEngine/Snow/SnowGrid.h"

namespace Kestrel
{
    namespace Snow
    {
        // EXP-06 proposals. The finest address is stable even while a tile
        // still owns one column. Split only where operations need detail.
        // Require <2 ms for every measured tick, including cold full occupancy.
        // See the 256² and 160² runs in
        // OloEditor/KestrelProject/docs/validation/snowpack-evidence.md.
        inline constexpr i32 kTiles = 40;
        inline constexpr i32 kSectors = kTiles * kTiles;
        inline constexpr i32 kHistoryHours = 72;
        inline constexpr i32 kResolution = kTiles * OloEngine::Snowpack::Grid::kSide;
        inline constexpr i32 kMaxWear = 1000;

        // Fluxes use the same area integral as Grid::IntegratedMass.
        // A sector is one permanent tile, regardless of subdivision.
        struct WindLoad
        {
            u32 Incoming = 0;
            u32 Outgoing = 0;
        };

        struct WindWindow
        {
            u64 Incoming = 0;
            u64 Outgoing = 0;
        };

        enum class Service : u32
        {
            None,
            Piste,
            Depot,
            Reservoir,
            Gun,
            TobogganRun // its bed is packed, its walls and waves are mended (#2185)
        };

        enum class Priority : u32
        {
            Natural,
            Normal,
            First
        };

        enum class Outcome : u32
        {
            Waiting,
            Packed,
            Natural,
            Steep,
            NoShift,
            NoSnow,
            NoFunds,
            Warm,
            NoRun,
            NoCoverage,
            Dry,
            Producing,
            Stocked,
            Working,
            Closed,
            Locked,
            Deep
        };

        // One order/report per construction object. A replacement has a new
        // asset and starts empty. Water is in milligrams throughout.
        struct Operation
        {
            u64 Id = 0;
            u64 Asset = 0;
            Service Kind = Service::None;
            Priority Order = Priority::Normal;
            Outcome Result = Outcome::Waiting;
            u64 Water = 0;
            i32 Units = 0; // cells groomed, litres sprayed, crew hours or a run's walls and waves mended
            i32 WetTenths = 0;
            i64 Cost = 0;
        };

        inline constexpr u64 kTankMg = 2'000'000'000'000ull;

        struct Field
        {
            OloEngine::Snowpack::Grid Grid{ kTiles };
            OloEngine::TArray<i32> Splits;
            OloEngine::TArray<i32> Wear = OloEngine::TArray<i32>(kTiles * kTiles, 0);

            u64 Hours = 0;
            OloEngine::TArray<WindLoad> WindHistory;
            OloEngine::TArray<u64> Drainage = OloEngine::TArray<u64>(kSectors, 0);

            OloEngine::TArray<Operation> Operations;

            // #1739 reads transport over the last 1..72 completed hours.
            [[nodiscard]] WindWindow RecentWind(i32 sector, u32 hours) const;
            // #1738 credits the difference from its last saved reading.
            [[nodiscard]] u64 Drained(i32 sector) const;

            // Derived from the weather block. Reconstructed on first use
            // after loading. Neither these caches nor UI invalidation is state.
            OloEngine::TArray<OloEngine::Climate::SiteDay> Sites;
            OloEngine::TArray<f32> Altitude;
            u64 CachedForcing = 0;
            bool CanDrift = false;
            OloEngine::TArray<i32> Lee;
            OloEngine::TArray<i32> Wind;
            u64 Revision = 1;
            u64 OperationsRevision = 1;
            u64 PublishedOperations = 0;
            u64 PublishedSite = 0;

            bool Refine(i32 tile);
        };
    } // namespace Snow

    struct KestrelSnowpackComponent
    {
        OLO_SERIALIZE(Skip)
        Snow::Field Mountain;
    };
} // namespace Kestrel
