# Integrated checkpoints and roadmap reconciliation

Status: consolidated v1.0 draft, adopted into the repository 2026-11-27 as documentation only (nothing here is implemented or human-playtested by adoption). Approved directions below are full-game design unless explicitly scoped; candidate algorithms, exact values and validation plans are not approved implementation mandates.

CP0's foundation has since been implemented in the native module; each topic's technical contract is listed in the [design index](../README.md#topic-specifications). CP1 scope gained advance-to ([D-14](#d-14)). No checkpoint is human-playtested yet.

## Design contract

Preserve full-game ambition and the current vertical-slice milestone unless explicitly revised. Build progressively playable integrated experiences rather than only isolated subsystems. Existing open and closed issues may conflict with the new design; audit actual code and issue acceptance criteria before proposing revisions. Reuse sound work and avoid duplicate ownership.

Suggested sequence, not approved issue order or dates: first descent → functioning business → congestion problem → difficult winter → entire year → different mountain → connected resorts → growing empire. Steam/feedback preparation starts early in parallel where possible. The First Fun Prototype is a validation checkpoint, not a replacement milestone.

Checkpoint plan reconciled with the backlog on 2026-11-28 (EXP-17 v0.3, owner decisions [AUD-21](../gameplay/guests-and-networks.md#aud-21) to [AUD-28](../gameplay/geography.md#aud-28)): CP0 foundation, CP1 First Descent ([#1865](https://github.com/drsnuggles8/OloEngineBase/issues/1865)), CP2 First Business ([#1866](https://github.com/drsnuggles8/OloEngineBase/issues/1866)), CP3 congestion as the First Fun Prototype ([#1867](https://github.com/drsnuggles8/OloEngineBase/issues/1867)) and the first external Steam playtest ([#1868](https://github.com/drsnuggles8/OloEngineBase/issues/1868), [AUD-26](steam-and-feedback.md#aud-26)), CP4 difficult winter, CP5 whole year on the real mountain, CP6 the vertical slice. Checkpoints set no dates; each carries representative-scale evidence from the start ([AUD-21](../gameplay/guests-and-networks.md#aud-21)). The "make it react" round ([D-22](../VISION.md#d-22), [#2170](https://github.com/drsnuggles8/OloEngineBase/issues/2170)) follows CP1. The owner's weekly Friday playtest starts on 8 January 2027 ([D-24](playtesting.md#d-24)).

## CP1 technical evidence

The [First Descent lab](headless-fixture.md#first-descent-lab) checks player commands,
native demand, guest circulation and replay on Slice Valley. The separate regional
network exercises 20,000 concurrent individual guests. Keep both sets of technical
results separate from human validation and from the busiest-view frame budget.
The owner alone answers “Is watching guests use what I built satisfying, and is the
pace right?” on the integrated Windows build. EXP-01 remains open.

## CP2 technical evidence

The [First Business lab](headless-fixture.md#first-business-lab) runs a season on the playable
valley and on a region past 20,000 concurrent guests, reconciles every pass, meal and wage with the
ledger, and measures demand against the day pass price. The [finance panel](../gameplay/economy.md#finance-panel-1866)
puts the same figures in front of the player. The human question stays the owner's: “Do I understand
why I made or lost money?” The price, demand and cost values are placeholders under EXP-05 and EXP-07.

## Decision records

<a id="aud-18"></a>

### AUD-18

**Disposition:** Accepted with owner concern.

Preserve ambitious full-game vision and existing June 30, 2027 vertical slice unless explicitly revised. Organize work around progressively playable integrated checkpoints. Owner notes existing GitHub issues no longer fully reflect approved design; audit both completed and open work against consolidated specifications and actual repository state, not just issue titles. Reuse sound work, document contradictions and dependencies, and propose changes before revising milestone or backlog. No new issue order/dates approved here. Public demo/release strategy remains deferred.

<a id="d-14"></a>

### D-14

**Disposition:** Accepted (owner decision, 2026-12-09).

Advance-to with player-chosen stop conditions is in CP1. Delivered by #1995: the HUD's advance dialog sends `Kestrel.AdvanceTo` with the chosen stop conditions ([advance to a target](simulation-clock.md#advance-to-a-target)). Provenance: [owner decisions of 2026-12-09 on #1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7551880990), item 14.

## Validation and acceptance (proposed test focus)

For each checkpoint define an executable play loop, technical evidence, human test plan and remaining risks. No backlog or milestone modifications in this package.

### CP1 construction verification

The building path exercises placement, pre-opening correction, current-price redo, a paid test run and first opening; since #1990 lifts, trails, grading and clearing are construction records on the same path. Verify that temporary closures preserve first opening and that later structural changes post as a paid replacement or demolition. `KestrelConstruction.*` covers the ledger, dependency and site refusals, injected failures (terrain and forest deltas included), save restoration, speed equivalence and a lift-kind and trail-kind record through the lifecycle. `KestrelConstructionScript.*` checks that the C# submission waits for the command point, that the building and cash views reflect the transaction, and that the build tool sends the grading a footprint stands on.

The prototype uses the experimental 100% developer refund, a 60-second simulated test, a test expense of 10 whole currency units, a demolition fee of 25 whole units and zero recovery. These scenario defaults are inputs to [EXP-03](../OPEN_QUESTIONS.md). The CP1 owner-local playtest asks whether building, testing and opening are clear, and whether first opening feels like a commitment. The CP1 network and lifecycle presentation remain #1845 and #1865 work.

## Related design decisions

VISION.md, [V-01](playtesting.md#v-01), [V-03](playtesting.md#v-03), [V-17](automated-balancing.md#v-17), [AUD-16](steam-and-feedback.md#aud-16)

See [decision index](../DECISIONS.md) and [open questions](../OPEN_QUESTIONS.md).
