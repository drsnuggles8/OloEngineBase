# Plan a complete tier: details

Stories, measurements and derivations behind the rules in
[rt-quality-pressure-plans-a-complete-tier.md](rt-quality-pressure-plans-a-complete-tier.md).

## Impostor layers had no casting card tier

Rule 1 of the guide.

Before #1870 no impostor layer had a casting card tier. The #1259 acceptance woodland's `Woodland
Pines` traced every pine as its 20,888-vertex mesh out to 420 m: 14–33 M vertices a refresh against
the 2.1 M-a-frame cap, so the shadow TLAS was withheld at every acceptance camera
(`pressure: frameWork`). A scratch copy of the scene with the pine impostor turned off planned 0
groups out at all five cameras, which isolated the cause. `CastingHasCardTier` now gives an impostor
layer a card tier when its card is the mesh's own bake (`CardUsesMeshBake`); a card drawn from the
layer albedo is still refused, because it is not that plant's silhouette.

## Refresh schedules under a walking actor

Rule 9 of the guide. All of it was found in the #1259 acceptance capture (`acceptance-hybrid`,
fixed 1/60 s step), where the herd walks through the grass; live edit-mode cells, where it stands
still, published the TLAS and hid all three causes.

**The velocity bound in the parameter hash.** The bound includes the interaction field's bend rate,
which moves every frame while an actor walks through a layer. Hashed into each group's parameters,
it reset 75–379 groups' histories a frame (the RT shadow and ReSTIR histories with them); the
refreshes overran the frame budget and the TLAS never got its `RecoveryFrames`, although the plan
fitted (0 groups out, 1.26 M of 2.1 M vertices). `RayTracedShadowPass` read 0.007 ms at every camera.
Out of the hash, the bound only schedules: one hysteresis bound per layer, kept by the producer
(`VegetationPolicy::ScheduleVelocityBound`: quarter octaves, rounded up, falling only below half),
which the plan charges and the cache cuts its buckets on.

**Judging a snapshot.** Reuse and hold read the largest bound seen since the snapshot was taken
(`VegetationPolicy::SnapshotVelocityBound`), stored before any refusal: a frame whose spike was
refused or deferred still counts on the slower frame after it. A group that was not queued for a
frame gets +inf (no reuse, no hold), since nothing recorded what ran through it then.

**A refresh at the deadline.** With the resets gone the TLAS was still withheld in a strict 30-frame
cycle at three cameras (head-closeup: 26 withheld, 4 published), while a once-a-second
`olo_rt_scene_stats` poll read the casters complete. The per-frame `rtVegetation` block in the
capture's `measurement-streaming.jsonl` showed why: proxies came due in a 6-frame pattern (50, 2,
65, 0, 39, 0 groups), the 50-group frame overran by two groups, and a refresh due exactly at the
deadline cannot be held a frame later, so both were refused and each refusal withheld the TLAS for
8 frames.

A refresh lands up to one step after its bucket edge, and a deferral adds one more, so
`VegetationPolicy::ProxyRefreshPeriod` is the deadline minus two steps (every frame under three).
One step early was not enough: the deferred age reached the deadline and held only when float
rounding fell under it.

**The step.** The period is cut on a schedule step the plan keeps and passes to the cache
(`ScheduleFrameStep`: the longest recent step, exactly, falling only below half). A raw step
measured every frame would move the period with frame-time jitter: at a wind time of 60 s, a
0.1 ms jitter moves `time / period` by about three buckets, re-bucketing every proxy. A step rounded
up to a quarter octave was tried and cut the period under four whole frames on a steady clock; the
extra 13 % refreshes dropped population-dolly to 243 of 596 frames published.

| capture, frames traced of 600 | head-closeup | head-backlit | coats-closeup | population-dolly | rapid-turn |
|---|---|---|---|---|---|
| master | 0 | 0 | 0 | 0 | 0 |
| reset fix only | 200 | 317 | 600 | 375 | 600 |
| final (two steps early, exact step) | 600 | 600 | 600 | 600 | 600 |
