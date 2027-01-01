#include "OloEnginePCH.h"

#include "OloEngine/Snow/Snowpack.h"

#include <algorithm>

namespace OloEngine::Snowpack
{
    namespace
    {
        constexpr i32 kMaxDryHours = 24 * 365;

        void Mix(i32& mass, i32& density, i32 added, i32 incomingDensity)
        {
            if (added <= 0)
                return;
            const i64 volume = static_cast<i64>(mass) * incomingDensity + static_cast<i64>(added) * density;
            mass += added;
            density = static_cast<i32>((static_cast<i64>(mass) * density * incomingDensity + volume / 2) / volume);
        }

        void Settle(Column& snow, const Parameters& model)
        {
            const bool wet = snow.Liquid > 0;
            if (snow.Fresh > 0)
            {
                const i32 rate = wet ? 6 : model.FreshSettlingHours;
                snow.FreshDensity += std::max(0, model.ColdDensity - snow.FreshDensity) / rate;
                const i32 aged = wet || snow.DryHours >= 72 ? snow.Fresh : snow.Fresh / 48;
                snow.Fresh -= aged;
                // What settles lies on top of the crust and hides it for good, as it did while
                // it was loose: as much snow as the crust weighs, and the crust is gone.
                snow.Crust = std::max(0, snow.Crust - aged);
                Mix(snow.Old, snow.OldDensity, aged, snow.FreshDensity);
            }
            if (snow.Old > 0)
            {
                // A trace of surface melt does not compact the entire base.
                const bool soaked = snow.Liquid > snow.Old / 50;
                const i32 target = soaked ? model.WetDensity : model.ColdDensity;
                const i32 period = soaked ? 36 : model.BaseSettlingHours;
                if (snow.OldDensity < target)
                    snow.OldDensity += (target - snow.OldDensity + period - 1) / period;
            }
        }

        void ExchangeHeat(Column& snow, i32 energy, i32 capacity)
        {
            energy += snow.Temperature * capacity;
            if (energy < 0)
            {
                const i32 frozen = std::min(-energy, snow.Liquid);
                snow.Liquid -= frozen;
                snow.Crust += frozen;
                Mix(snow.Old, snow.OldDensity, frozen, 900);
                snow.Temperature = std::max(-800, (energy + frozen) / capacity);
                return;
            }
            snow.Temperature = 0;
            const i32 surface = std::min(energy, snow.Fresh);
            snow.Fresh -= surface;
            const i32 base = std::min(energy - surface, snow.Old);
            snow.Old -= base;
            snow.Crust = std::max(0, snow.Crust - base);
            snow.Liquid += surface + base;
        }
    } // namespace

    bool Column::IsValid() const
    {
        return Fresh >= 0 && Old >= 0 && Liquid >= 0 && Crust >= 0 && Crust <= Old &&
               static_cast<i64>(Fresh) + Old + Liquid <= kMaxMass &&
               FreshDensity >= 50 && FreshDensity <= 900 && OldDensity >= 50 && OldDensity <= 900 &&
               Temperature >= -800 && Temperature <= 0 && DryHours >= 0 && DryHours <= kMaxDryHours;
    }

    void Deposit(Column& snow, i32 fresh, i32 old, i32 density)
    {
        Mix(snow.Fresh, snow.FreshDensity, fresh, density);
        Mix(snow.Old, snow.OldDensity, old, density);
    }

    i32 AdvanceHour(Column& snow, Forcing weather, const Parameters& model)
    {
        const i32 precipitation = weather.Snow + weather.Rain;
        if (snow.Mass() == 0 && weather.Snow == 0)
            return weather.Rain;
        // Bound accumulation even in a permanently frozen climate. Saturation
        // is exported in drainage, so the water balance still closes.
        const i32 accepted = std::min(kMaxMass - snow.Mass(), precipitation);
        const i32 solid = std::min(accepted, weather.Snow);
        Deposit(snow, solid, 0, model.FreshDensity);
        snow.Liquid += accepted - solid;
        snow.DryHours = solid > 0 ? 0 : std::min(kMaxDryHours, snow.DryHours + 1);

        const i32 air = weather.Air - snow.Temperature;
        // Specific heat / latent heat is about 1/160 K⁻¹. Limit the
        // thermally active surface to 40 mm SWE.
        const i32 capacity = std::clamp((snow.Fresh + snow.Old) / 1600, 1, 25);
        const i32 convection = air * std::min(model.AirMeltPerDegree / 10, capacity) +
                               std::max(0, weather.Air) * std::max(0, model.AirMeltPerDegree / 10 - capacity);
        const i32 radiation = model.OverheadMelt * weather.Insolation / 1000 - model.ClearSkyLoss;
        const auto rainHeat = static_cast<i32>(static_cast<i64>(weather.Rain) * std::max(0, weather.Air) / 800);
        ExchangeHeat(snow, convection + radiation + rainHeat, capacity);
        Settle(snow, model);

        const i32 retained = static_cast<i32>(static_cast<i64>(snow.Old + snow.Fresh) * model.RetentionPermille / 1000);
        const i32 drainage = std::max(0, snow.Liquid - retained);
        snow.Liquid -= drainage;
        if (snow.Mass() == 0)
            snow = {};
        return precipitation - accepted + drainage;
    }

    i32 Driftable(const Column& snow, i32 wind, const Parameters& model)
    {
        if (snow.Liquid > 0 || wind <= model.DriftThreshold)
            return 0;
        return std::min(snow.Fresh / 8, (wind - model.DriftThreshold) * 20);
    }
} // namespace OloEngine::Snowpack
