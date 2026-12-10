# Modding, content integrity and sharing

Status: consolidated v1.0 draft, adopted into the repository 2026-11-27 as documentation only (nothing here is implemented or human-playtested by adoption). Approved directions below are full-game design unless explicitly scoped; candidate algorithms, exact values and validation plans are not approved implementation mandates.

## Design contract

Official and community content use a documented parseable versioned pipeline: stable identifiers, validation, dependencies and migration. Support maps, scenarios, equipment, models, buildings, configuration and shareable creations; gameplay extension API and licensing remain open. Data/asset modding should not require recompilation. Never silently delete incompatible content from a player’s resort.

Content integrity is distinct from anti-cheat. Permit customization and explain official scenario eligibility; do not obscure data just to discourage edits. Candidate implementation: build-generated manifest, deterministic semantic fingerprint of effective gameplay definitions, content provenance in saves/replays/reports and scenario-specific eligibility history. Hashing, signing, encoding and eligibility matrices are proposals. Client-side checks are not tamper-proof; no mandatory online enforcement or intrusive anti-cheat.

## Decision records

<a id="s-16"></a>

### S-16

**Disposition:** Accepted direction.

Given OloEngine's public development, make it easy for players to create their own missions, scenarios, maps, models and other content. Official content should use the same data-driven foundations. Editor, packaging, compatibility, distribution and scripting/security details remain open.

<a id="p-20"></a>

### P-20

**Disposition:** Strong acceptance.

Broad moddability of data, assets, models, maps, scenarios and eventual gameplay extensions; official content uses the same documented foundations where practical.

<a id="p-21"></a>

### P-21

**Disposition:** Strong acceptance.

Sharing maps, building templates, blueprints, screenshots and complete resort states. Terrain-dependent imports require validation.

<a id="aud-17"></a>

### AUD-17

**Disposition:** Accepted content direction; integrity mechanism proposed.

Official and community content use a documented, parseable, versioned data-driven pipeline with stable identifiers, validation and save migration. Owner asks how to prevent cheating by editing content files; reconcile with AUD-12 (no intrusive anti-cheat, transparent official-completion eligibility). Human-readable authoring is not to be sacrificed for obscurity. See proposed content-integrity design below; exact encoding, packaging, fingerprint format and achievement eligibility remain open. Native extension API, game/content licensing and distribution rights remain separate decisions.

<a id="d-1"></a>

### D-1

**Disposition:** Accepted (owner decision, 2026-12-09).

A running world pins the content snapshot it starts with. A checkpoint records that snapshot's fingerprint, not the definitions: restoring it is refused until the project's current content has the same fingerprint. Hot reload changes the definitions available to worlds started afterwards, never a running world. Implemented by #1982 ([deterministic core](../validation/deterministic-core.md#the-state-digest), [content definitions](../validation/content-definitions.md)). Provenance: [owner decisions of 2026-12-09 on #1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7551880990), item 1.

## Validation and acceptance (proposed test focus)

Validate references, malformed packages, migrations, cosmetic versus gameplay changes, modified-then-restored saves and reproducibility.

## Related design decisions

[AUD-12](../gameplay/scenarios-and-events.md#aud-12), [AUD-13](../gameplay/construction.md#aud-13), [AUD-19](../validation/automated-balancing.md#aud-19), [V-09](../validation/steam-and-feedback.md#v-09)

See [decision index](../DECISIONS.md) and [open questions](../OPEN_QUESTIONS.md).
