# Snow, mountain operations and weather

Status: consolidated v1.0 draft, adopted into the repository 2026-11-27 as documentation only (nothing here is implemented or human-playtested by adoption). Approved directions below are full-game design unless explicitly scoped; candidate algorithms, exact values and validation plans are not approved implementation mandates.

## Design contract

Snow is a signature simulation system: persistent spatial conditions, snowfall, ice/powder, compaction, melt, grooming and traffic wear. Weather varies across a mountain; forecast uncertainty and climate evolution affect investments. Snowmaking has physical coverage, water and weather constraints; detailed utility networks are not required by default. Grooming uses fleets, terrain capabilities and automatic priorities; preserve deliberately ungroomed areas.

No destructive natural disasters. Avalanche mechanics emphasize abstract protection and off-piste guest risk; exact restrictions are open. Occasional visible avalanche incidents with guest exposure, patrol response and consequences are in scope, and never damage lifts or buildings ([AUD-24](#aud-24)). Configurable wind/realism restrictions and environmental settings preserve player choice. Keep environmental and operational effects independent of rendering. Use gameplay-driven multiresolution state and conserve snow mass/history during refinement; benchmark alternatives, including piste-aligned fields with no double ownership of mass.

Competent automation is the baseline; optional manual optimization rewards better decisions, not more clicks.

The Slice Valley implementation uses two historical station baselines and a terrain field for
local winds, cold pools and aspect. Its hourly weather drives the [snowpack and depth and
quality maps](snowpack.md) (#1737). Each guest wears the sampled part of a run. [Night shifts and snow guns](snowpack.md#night-shifts-and-snow-guns) use the same field. See the [weather model and verification](../validation/climate-weather.md).

## Decision records

<a id="w-03"></a>

### W-03

**Disposition:** Accepted.

Correlated regional weather and local microclimate variation. Use climate data and, where obtainable and suitable, historical resort snow reports to establish and validate regional historical inputs. Sources, rights, quality, coverage and resolution must be checked; no source is yet selected.

<a id="w-04"></a>

### W-04

**Disposition:** Accepted.

In-depth persistent spatial snow simulation is a priority: different snow types, accumulation, depth, density, surface state, local conditions, usage and history. Scientific fidelity is subordinate to gameplay and computational budgets, but snow should not be reduced to a cosmetic or global quality scalar.

<a id="w-05"></a>

### W-05

**Disposition:** Accepted.

Skier traffic changes snow condition and wear; width, traffic distribution and grooming matter. Authoritative wear is independent of camera/rendering LOD.

<a id="w-06"></a>

### W-06

**Disposition:** Accepted.

Intermediate snowmaking model: physical equipment and reservoirs, water availability and weather-dependent production; pipes, electricity and detailed engineering abstract initially.

<a id="w-07"></a>

### W-07

**Disposition:** Accepted.

Automated grooming using fleets, capacity and priorities. Players may explicitly leave areas ungroomed. Some terrain exceeds the capabilities of available grooming technology; later equipment/expertise may make more terrain feasible. Exact thresholds and equipment types are open.

<a id="w-08"></a>

### W-08

**Disposition:** Accepted.

Useful forecasts with uncertainty and operational implications; historical technology may improve information. Same information constraints for AI and human operators.

<a id="w-09"></a>

### W-09

**Disposition:** Accepted direction; configurable.

Local wind and equipment-specific operating limits matter; allow players to disable or simplify realism-related weather interruptions. Exact settings and scope remain open.

<a id="w-10"></a>

### W-10

**Disposition:** Accepted with modification.

Abstract avalanche control/protection and risk assessment rather than destructive avalanche simulation. Avalanche hazard is particularly relevant to off-piste guests. Owner prefers not to have avalanches damage or directly affect lifts. Closures/guest exposure/mitigation are gameplay candidates; the exact scope of piste closures and safe fallback is to be prototyped.

<a id="w-11"></a>

### W-11

**Disposition:** Accepted.

Configurable long-term regional climate evolution, distinct from year-to-year variability; affects strategies across decades.

<a id="w-13"></a>

### W-13

**Disposition:** Accepted direction.

Optional night skiing with suitable lighting and operating hours; potential tech-tree unlock. Exact gating and economics remain hypotheses.

<a id="w-15"></a>

### W-15

**Disposition:** Accepted.

Environmental and historical planning overlays, strategic suitability, current conditions and forecasts, consistent with earlier resort-map decisions.

<a id="w-16"></a>

### W-16

**Disposition:** Accepted with explicit exclusion.

Configurable environmental rules and fair presets; no destructive natural disasters, including as an advanced setting. Weather challenges should remain understandable and manageable.

<a id="w-17-w-18"></a>

### W-17–W-18

**Disposition:** Accepted.

Prototype interactions early; weather should present meaningful, fair choices and clear responses. Teach interventions through tutorials, documentation, contextual warnings and SimCity-style advisors (e.g. economy, traffic, mountain operations), not just raw statistics.

<a id="aud-05"></a>

### AUD-05

**Disposition:** Accepted direction.

Gameplay-driven multiresolution snow state independent of camera; preserve snow mass/history across refinement, and keep visual tracks separate from authoritative wear. Benchmark adaptive spatial grids and possible piste-aligned operational fields; avoid double ownership of snow mass. Numerical representation and resolution are engineering experiments, not product decisions.

<a id="aud-15"></a>

### AUD-15

**Disposition:** Accepted.

Competent default automation, policy customization and optional expert intervention; reward improved decisions rather than repeated clicking. Preserve strategic/creative/tactical agency and reduce administrative repetition. Respect delegated authority and explain effective inherited settings. A successful mature resort may legitimately require less attention. Exact default policy competence, optimization advantages and override interactions remain playtest questions.

<a id="aud-24"></a>

### AUD-24

**Disposition:** Accepted (owner decision, 2026-11-28; refines W-10).

Actual visible avalanche incidents are wanted, with guest risk, ski patrol response and rescue, closures with stated reasons, and appropriately attributed consequences. They never damage lifts or buildings and there is no infrastructure-destruction simulation ([W-16](#w-16)); the player's resort is never destroyed. Authoritative incident state and its visual presentation are separate. Exact triggering, frequency, control measures and presentation fidelity are open experiments; avoid both a merely invisible abstract penalty and a full destructive physical avalanche solver. This updates the earlier abstract-only candidate in [W-10](#w-10). Provenance: [owner decisions of 2026-11-28 on #1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7241796309), Q12.

<a id="d-11"></a>

### D-11

**Disposition:** Accepted (owner decision, 2026-12-09).

Slice Valley adds a second, high-altitude GeoSphere station to calibrate altitude gradients, and uses the oldest available normals as the nearer proxy for 1950, once their licence is checked. Implemented by #1992: Schmittenhöhe (1964 m) beside Zell am See, 1961–1990 normals, both CC BY 4.0 ([sources and calibration](../validation/climate-weather.md#sources-and-calibration)). Provenance: [owner decisions of 2026-12-09 on #1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7551880990), item 11.

<a id="d-12"></a>

### D-12

**Disposition:** Accepted (owner decision, 2026-12-09).

Weather variability (a seasonal anomaly, daily and monthly spread calibrated to observed data) is fixed before snowpack (#1737). Implemented by #1992 ([Slice Valley weather](../validation/climate-weather.md)). Provenance: [owner decisions of 2026-12-09 on #1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7551880990), item 12.

<a id="d-26"></a>

### D-26

**Disposition:** Accepted (owner decision, 2026-12-22).

Runs need snow. A run closes when it has not enough snow, and guests never ski or snowboard on grass. There is a minimum depth for opening, an automatic close below it with the reason shown, and a forecast of when the run may open. The quality of the snow surface changes speed, falls and satisfaction. Thresholds are content values.

Delivered by #2169 ([runs need snow](snowpack.md#runs-need-snow)). Provenance: [owner decision of 2026-12-22 on #2169](https://github.com/drsnuggles8/OloEngineBase/issues/2169#issuecomment-7962347875).

<a id="d-27"></a>

### D-27

**Disposition:** Accepted (owner decision, 2026-12-22).

Every winter is different, from year to year, from game to game and from region to region. A new game gets its own seed, shown and enterable. The first winter of a new game is an easy one, with enough snow that the first run opens in reasonable time ([the rule](../validation/first-winter.md#the-first-game)); a number the player types counts as it is, and later winters are left to chance. The choice between realistic, historical and random weather is #2184.

Delivered by #2169 for new games ([packaged start](../../../../docs/ops/shipping.md)). Provenance: [owner decision of 2026-12-22 on #2169](https://github.com/drsnuggles8/OloEngineBase/issues/2169#issuecomment-7962347875), changed from "a fair, normal winter" by the [owner decision of 2026-12-23](https://github.com/drsnuggles8/OloEngineBase/issues/2169#issuecomment-7991261523).

## Validation and acceptance (proposed test focus)

Compare snow resolution/cost/accuracy, vulnerable return routes, scarce water, steep grooming, powder days and weather fairness; verify mass and camera independence.

## Related design decisions

[C-11](construction.md#c-11), [G-09](guests-and-networks.md#g-09), [G-17](guests-and-networks.md#g-17), [AUD-02](time-and-history.md#aud-02), [AUD-19](../validation/automated-balancing.md#aud-19), [U-11](../experience/advisors-and-onboarding.md#u-11)

See [decision index](../DECISIONS.md) and [open questions](../OPEN_QUESTIONS.md).
