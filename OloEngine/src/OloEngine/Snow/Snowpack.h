#pragma once

#include "OloEngine/Core/Base.h"

namespace OloEngine::Snowpack
{
    inline constexpr i32 kMaxMass = 100'000'000;

    // One square metre. Masses are micrometres of water equivalent (g/m²),
    // density kg/m³, temperature tenths of a degree C. Crust is part of the
    // old layer, never a third source of mass. All history is per unit area.
    struct Column
    {
        i32 Fresh = 0;
        i32 Old = 0;
        i32 Liquid = 0;
        i32 Crust = 0;
        i32 FreshDensity = 100;
        i32 OldDensity = 250;
        i32 Temperature = 0;
        i32 DryHours = 0;

        [[nodiscard]] i32 Mass() const
        {
            return Fresh + Old + Liquid;
        }
        [[nodiscard]] i32 DepthMm() const
        {
            return Fresh / FreshDensity + Old / OldDensity;
        }
        [[nodiscard]] bool IsValid() const;
        auto operator==(const Column&) const -> bool = default;
    };

    struct Forcing
    {
        i32 Snow = 0;
        i32 Rain = 0;
        i32 Air = 0;        // tenths of a degree C
        i32 Insolation = 0; // 0..1000, projected onto the slope, after clouds
        i32 Wind = 0;       // tenths of a metre per second
    };

    // EXP-06 proposed hourly response. Energy terms are expressed as the
    // equivalent melt in g/m² to avoid a second conversion at every cell.
    struct Parameters
    {
        i32 FreshDensity = 100;
        i32 ColdDensity = 320;
        i32 WetDensity = 450;
        i32 AirMeltPerDegree = 130;
        i32 OverheadMelt = 1600;
        i32 ClearSkyLoss = 110;
        i32 RetentionPermille = 55;
        i32 DriftThreshold = 55;
        // Hours in which dry snow closes most of its gap to ColdDensity: the loose layer, and the base under it.
        i32 FreshSettlingHours = 32;
        i32 BaseSettlingHours = 144;
    };

    // Returns drainage. A positive energy balance first warms the pack, then
    // melts it. Cooling freezes retained water before chilling the snow.
    i32 AdvanceHour(Column& snow, Forcing weather, const Parameters& model = {});
    // Flush deposited material into the appropriate layer, mixing by volume.
    void Deposit(Column& snow, i32 fresh, i32 old, i32 density);
    [[nodiscard]] i32 Driftable(const Column& snow, i32 wind, const Parameters& model = {});
} // namespace OloEngine::Snowpack
