# Geography and land development

Status: consolidated v1.0 draft, adopted into the repository 2026-11-27 as documentation only (nothing here is implemented or human-playtested by adoption). Approved directions below are full-game design unless explicitly scoped; candidate algorithms, exact values and validation plans are not approved implementation mandates.

## Design contract

Base official regions on real mountains and available environmental data wherever practical; fictional maps are valid. Elevation, slope, aspect, wind, geology, vegetation, water and regional regulations change what a resort can achieve. Land rights, concessions and technology govern expansion. Region extent follows geographical requirements, not an assumed fixed prototype size. Preserve real terrain proportions and restrict major earthworks through cost and feasibility.

Use data provenance and authored adjustments transparently. Do not present synthetic local snowfall or estimated historical prices as measured facts.

Synthetic mountains may stand in for prototypes and labs if player-facing maps look and feel like real mountains; real terrain enters gameplay as soon as it is available ([AUD-28](#aud-28)).

Slice Valley imports the geographic origin, compass and altitude datum with its terrain. The
shared frame drives world-position weather samples, lighting and cloud heights. The
[terrain import guide](../../../../docs/guides/real-terrain-import.md) documents the projection.

## Decision records

<a id="w-01"></a>

### W-01

**Disposition:** Accepted.

Geography is a strategic resource: realistic local snowfall, slope, elevation, aspect, wind exposure, geology, water and avalanche susceptibility affect development and operations.

<a id="w-02"></a>

### W-02

**Disposition:** Accepted.

Official maps should have distinct gameplay identities and be modeled on actual mountain data where possible; this builds on the existing real-terrain roadmap.

<a id="w-12"></a>

### W-12

**Disposition:** Accepted.

Abstract environmental impact and government/development relationships, with region-specific rules and expectations (e.g. Austria versus USA); avoid excessive micromanagement. No assertion that a particular country's actual laws have been modeled.

<a id="w-14"></a>

### W-14

**Disposition:** Accepted.

Real geographical data as the preferred starting point, with authored gameplay adjustments and fictional maps also supported. Data-driven maps and eventual community content are compatible; release/editor scope open.

<a id="aud-28"></a>

### AUD-28

**Disposition:** Accepted (owner decision, 2026-11-28).

Synthetic mountains are acceptable for prototypes and Gameplay Labs provided player-facing maps keep realistic terrain scale, slopes, ridges, valleys and visual coherence, so they look and feel like actual mountains. Controlled synthetic fixtures for automated correctness and scale tests may be deliberately simple or pathological. Real-data import, provenance and forest and terrain work progress in parallel, and real geography enters gameplay as soon as feasible. The vertical slice keeps its real mountain. Provenance: [owner decisions of 2026-11-28 on #1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7241796309), Q8.

<a id="d-15"></a>

### D-15

**Disposition:** Accepted (owner decision, 2026-12-09).

The far-field terrain of #1733 includes the horizon beyond the 10 km box, not only the box itself. Provenance: [owner decisions of 2026-12-09 on #1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7551880990), item 15.

<a id="d-28"></a>

### D-28

**Disposition:** Accepted (owner decision, 2026-12-23).

A new game starts higher up the mountain, where the first run opens in most winters, not on the valley floor. The start area is a level shelf at 1,543 m around (3545, −2805) metres, with a gentle first slope behind it and 300 m of mountain above. The climate and the [snow a run needs](snowpack.md#runs-need-snow) stay as they are. The exact spot, the clearing in the forest around it and the opening view, which looks out over the slope and down the valley, are proposals, judged at a playtest.

Delivered by #2169 ([the first winter](../validation/first-winter.md)). Provenance: owner decision of 2026-12-23 in the #2169 work session, on the finding that a run on the valley floor never opens in 38% of winters.

<a id="d-30"></a>

### D-30

**Disposition:** Accepted as a direction (owner decision, 2026-12-25). Details wait for a design session.

**The village beside the resort.** The player builds everything in the resort, wherever they want: lifts, tickets, rental, ski school, restaurants, workshop. The village is there from the start and is not the player's. Guests on foot come from it. It is a living place beside the resort and grows by itself when the resort does well. A lift may start at the edge of the village or far away from it; both kinds of resort work.

Growth is a later feature ([#2299](https://github.com/drsnuggles8/OloEngineBase/issues/2299)). In the first version the village does not change ([#2209](https://github.com/drsnuggles8/OloEngineBase/issues/2209)).

<a id="d-31"></a>

### D-31

**Disposition:** Accepted as a direction (owner decision, 2026-12-25). Details wait for a design session.

**More arrival places.** The player can unlock another place where guests arrive, and so open a second part of the mountain. It has to make sense where it stands; connecting it by road to an existing road is the owner's idea for that. Guests choose where they arrive: a place with no lifts or buildings near it gets nobody. Pointing at an arrival place shows a small box with limited information about how many guests arrive there.

This is a later feature ([#2298](https://github.com/drsnuggles8/OloEngineBase/issues/2298)).

## Validation and acceptance (proposed test focus)

Compare two contrasting regions; validate geography-based cost and operational differences, data coverage, licensing and reproducible processing.

## Related design decisions

[AUD-20](../content/regional-and-historical-data.md#aud-20), [C-04](construction.md#c-04), [C-06](construction.md#c-06), [A-03](empire-and-acquisitions.md#a-03), [U-02](../experience/UX.md#u-02)

See [decision index](../DECISIONS.md) and [open questions](../OPEN_QUESTIONS.md).
