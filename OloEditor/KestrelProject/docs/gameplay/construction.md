# Construction and terrain editing

Status: consolidated v1.0 draft, adopted into the repository 2026-11-27 as documentation only (nothing here is implemented or human-playtested by adoption). Approved directions below are full-game design unless explicitly scoped; candidate algorithms, exact values and validation plans are not approved implementation mandates.

Implemented since adoption: the red/yellow/green lifecycle, pre-opening undo and redo, paid test runs, replacement and demolition for buildings (#1850), with the terrain pinned at world start ([D-3](#d-3)); since #1990 for every construction record kind (building, lift, trail, grading and forest clearing), with footprints, terrain and forest deltas carried by the same transactions, and undo that passes over steps that can no longer be undone. Technical contract: [construction transactions](construction-transactions.md). The [lift tool](lift-tool.md) (#1741) builds lifts with assisted tower engineering, optional fine-tuning (pinned and raised towers, [C-03](#c-03)), a reason for every refusal and crossings checked in 3D ([AUD-23](#aud-23)). The [trail tool](piste-network.md#building-a-named-trail) adds variable-width corridors, branches, joins, names, difficulty assessment and tree exclusion on test parcels (#1742). Placing a building or a lift levels the ground under it, priced by volume ([level ground](construction-transactions.md#level-ground), #2157). While placing a building, the preview shows the real model in transparent grey (or red when it cannot be built) at the exact place, height and heading it will stand at, with a faint second pass without depth test so parts buried in a slope or overlapping an existing building stay readable; preview models are preloaded at world start so the first preview does not stall, falling back to the pad outline alone when a model handle is unavailable (#2287). Full-mountain grading and clearing as the player's own tools belong to #1855. Human validation remains outstanding.

## Design contract

The player creates functional infrastructure directly on the mountain. Free-form lifts and pistes receive live geometry/cost/rights validation and optional precision aids; buildings support attractive ready-made variants and optional customization. Preserve the terrain as a meaningful constraint.

The operating lifecycle is red (closed), yellow (test run), green (open). Only lifts are tested; buildings and pistes go directly from closed to open without a test (owner decision of 2026-12-25 ([#2287](https://github.com/drsnuggles8/OloEngineBase/issues/2287)) and 2026-12-30; pistes since [owner CP1 playtest, #2068](https://github.com/drsnuggles8/OloEngineBase/issues/2068)). Construction may be corrected before first opening only where the underlying transaction is safe. Opening is the irreversible operational refund boundary; later closure or retesting never restores the original refund. Keep structural modification and demolition separate from preview editing. Handle terrain, rights, reservations and dependent objects transactionally even before opening. No ordinary passenger revenue during testing. The experimental developer-default refund for an eligible pre-opening correction is 100 % ([AUD-22](#aud-22)). Lift lines may cross when a conservative clearance check passes ([AUD-23](#aud-23)).

First opening starts depreciation. Pre-opening undo reverses capital expenditure in the current
month and leaves test expenses posted. Paid replacement and demolition recover the same configurable
share of original cost. A replacement has a new asset and begins depreciating when it opens.
See the [resort ledger](ledger.md#rules).

Blueprints describe designs, not paid assets or reservations. Revalidate all dependencies and prices against the destination at placement. Do not implement persistent project-management commitments as an accepted requirement.

## Decision records

<a id="c-01"></a>

### C-01

**Disposition:** Accepted.

Hybrid construction: free-form infrastructure and accessible functional buildings, with optional creative customization.

<a id="c-02"></a>

### C-02

**Disposition:** Accepted direction; representation provisional.

Editable splines are the preferred authoring approach unless a demonstrably better interaction or representation exists. Pistes may split, join and offer independently rated alternatives (e.g. a black shortcut branching off a longer red route). The owner accepts the corridor/branching approach, including locally adjustable boundaries. Splines remain the preferred authoring representation rather than a mandatory internal format.

<a id="c-03"></a>

### C-03

**Disposition:** Accepted.

Lift construction must be realistic but intuitive, with automatic engineering assistance and optional fine-tuning. Equipment and alignment choices must have genuine capacity and operational consequences. No mandatory detailed ropeway engineering.

<a id="c-04"></a>

### C-04

**Disposition:** Accepted.

Terrain reshaping is very limited in ordinary play, primarily constrained by meaningful costs. Preserve geography as a challenge; do not make bulldozing a cheap universal solution. Allow useful localized grading, foundations and other engineering works, including reservoirs for snowmaking. The owner approves volume-based cut/fill pricing and wants substrate (soil versus hard rock) to affect cost. Exact coefficients, physical limits and creative-mode exceptions remain open.

<a id="c-05"></a>

### C-05

**Disposition:** Accepted.

Functional hotels, restaurants and other buildings with optional variants, decorations and modular customization; focus on resort building rather than compulsory architectural micromanagement.

<a id="c-06"></a>

### C-06

**Disposition:** Accepted.

Land/construction rights and available technology together determine expansion opportunities. A map can contain multiple resorts; ownership is distinct from physical connectivity. The owner proposes an abstract government-influence mechanism for obtaining land rights. The exact mechanism, eligibility and research gates remain open; transparent permit/relationship rules are a design hypothesis, not an approved implementation.

<a id="c-07"></a>

### C-07

**Disposition:** Accepted; superseded details by AUD-01.

Construction undo and recoverable percentage are important, with configurable defaults. Free preview editing; before first opening, transaction-safe corrections and configurable refunds. First green/open operation ends construction undo; closure or retesting does not restore it. Paid modifications/demolition afterward. Exact eligibility for pre-opening side effects, rates and test interaction remain open.

<a id="c-08"></a>

### C-08

**Disposition:** Preferred direction; validate.

Owner leans toward immediate construction and prioritizes fun over realism. Competitor comparison supports instant default construction with optional planning/animation. Delayed projects are an optional hypothesis, not a requirement. See T-05.

<a id="c-09"></a>

### C-09

**Disposition:** Accepted direction.

Piste difficulty must account for more than steepness: geometry, visibility, snow and weather conditions, informed by real-world practices. Support regional rating conventions including black/double-black diamonds where appropriate. Separate assessed baseline difficulty, advertised rating and current conditions. The owner supports consequences for misrating: advertising a run as easier than it really is can increase accidents; overstating challenge can disappoint experienced guests. Exact override range, safety rules and behavioral model remain open.

<a id="c-10"></a>

### C-10

**Disposition:** Accepted direction; elaborated by U-08 and P-21.

Provide readable interactive lift and piste maps with selectable visual styles, useful planning/management views and export/sharing. Derive them from the live network. Exact map generation and supported construction interactions require UX experiments.

<a id="c-11"></a>

### C-11

**Disposition:** Accepted direction.

Include meaningful snowmaking infrastructure such as water reservoirs. The player should be able to invest in cheaper or more reliable snow production through infrastructure placement. The owner prefers a somewhat abstract utility model and is unsure whether precise electricity prices/energy calculations add enough gameplay; test before committing. Reservoirs, water availability, snowmaking coverage and plausible weather constraints are the desired direction; physical pipe routing, detailed pressure/energy and electricity price exposure remain hypotheses. No free or unlimited snow.

<a id="aud-01"></a>

### AUD-01

**Disposition:** Accepted direction; prototype details open.

Owner proposes RollerCoaster Tycoon-style red (closed/construction), yellow (test run), green (open) operating states. Before the first opening, construction corrections and configurable undo refunds remain possible where transactionally safe. Yellow is a meaningful visible test without ordinary paying guests; green activates normal operational participation. Once opened, subsequent structural changes and removal use ordinary modification/demolition costs; returning to red or yellow must not reset refund eligibility. Bulk opening and a simple lifecycle for decorations are proposed refinements, not separately owner-approved details; the sticky ever-opened state and paid short test runs were accepted as built ([D-7](#d-7)), and later scoped so only lifts are tested while buildings and pistes open directly (owner decision of 2026-12-25 ([#2287](https://github.com/drsnuggles8/OloEngineBase/issues/2287)) and 2026-12-30). Pre-opening terrain, land, demand and dependency effects must be deferred or handled transactionally; no duplicate refunds, income or restoration. Exact refund rates and testing duration remain experimental.

<a id="aud-13"></a>

### AUD-13

**Disposition:** Accepted.

Blueprints are reusable editable construction descriptions, not reservations, assets or financial commitments. Revalidate terrain, rights, technology, collisions, dependencies and current prices at placement; use ordinary authoritative construction commands. Elaborate persistent multi-project management remains deferred.

<a id="aud-22"></a>

### AUD-22

**Disposition:** Accepted as an experimental default (owner decision, 2026-11-28).

An eligible, transaction-safe correction made before an object's first opening refunds 100 % of the amount actually paid as the developer default. It is an experimental value: configurable refund rates and demolition recovery remain tunables (EXP-03), and the ordinary rate stays bounded between 0 and 100 %. Operating costs already incurred, such as a test run's, are not refunded because construction is undone. Redo re-quotes at current prices ([AUD-13](#aud-13)). Provenance: [owner decisions of 2026-11-28 on #1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7241796309), Q10.

<a id="aud-23"></a>

### AUD-23

**Disposition:** Accepted (owner decision, 2026-11-28).

Lift crossings are not prohibited categorically. A crossing is allowed when geometric and operational constraints permit: appropriate 3D separation under relevant operating conditions, accounting for cable sag, carrier envelope and swing, tower and station geometry, and equipment-specific limits. Validation is conservative and every refusal states its reason. Exact clearance values are research and tuning decisions in game terms, not real-world engineering certification. Provenance: [owner decisions of 2026-11-28 on #1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7241796309), Q11.

<a id="d-3"></a>

### D-3

**Disposition:** Accepted (owner decision, 2026-12-09).

Terrain is authored content: the construction parcel's height samples and mapping are fingerprinted when the world starts, checkpoints restore that fingerprint, and placement refuses terrain that differs from it. Sculpting terrain during play will be a command, not a direct edit. Implemented by #1984 ([construction transactions](construction-transactions.md#validation-and-refusals), [deterministic core](../validation/deterministic-core.md)). Provenance: [owner decisions of 2026-12-09 on #1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7551880990), item 3.

<a id="d-7"></a>

### D-7

**Disposition:** Accepted (owner decision, 2026-12-09).

The [AUD-01](#aud-01) refinements as built are accepted: the sticky ever-opened flag (closing or retesting after first opening never restores the refund) and paid test runs (the test expense stays posted when a lift is undone). Only lifts are tested; buildings and pistes open directly without a test. Bulk opening and the lifecycle for decorations remain proposed. As built: [construction transactions](construction-transactions.md#lifecycle). Provenance: [owner decisions of 2026-12-09 on #1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7551880990), item 7; owner decision of 2026-12-25 ([#2287](https://github.com/drsnuggles8/OloEngineBase/issues/2287)) and 2026-12-30.

## Validation and acceptance (proposed test focus)

Build/test/open/close/remove; undo/redo with price changes, land rights and dependent edits; save/load; no duplicate recovery; assess test-run UX and paid modifications.

## Related design decisions

[T-05](time-and-history.md#t-05), [AUD-04](guests-and-networks.md#aud-04), [AUD-06](economy.md#aud-06), [AUD-07](empire-and-acquisitions.md#aud-07), [U-07](../experience/UX.md#u-07), [P-03](progression-and-research.md#p-03), [P-21](../content/modding-and-sharing.md#p-21)

See [decision index](../DECISIONS.md) and [open questions](../OPEN_QUESTIONS.md).
