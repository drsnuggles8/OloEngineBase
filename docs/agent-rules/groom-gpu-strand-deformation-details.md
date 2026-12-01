# Deforming a bound coat on the GPU: details

The stories and measurements behind [groom-gpu-strand-deformation.md](groom-gpu-strand-deformation.md).

## A rest stream built off the main thread (#1839)

**What it cost.** The #1799 Release baseline found one frame of 283-436 ms at a fixed point of the
coats-closeup and population-dolly trajectories, in every run of every cell. The editor log showed
the two horse coats building their rest streams in it: 428 k and 489 k segments, 124 and 142 MiB.
Both coats were already on screen. A coat that crosses into a finer tier needs a stream with a new
key (`RestStreamKey`: representation, strand budget, coat digest, binding), and
`DecideGroomFirstBuild` admits a coat already in the cache unconditionally, so the whole walk, the
caster's order and pose and the upload ran inside that one frame.

**Why the previous tier, not a floor or a coarse stride.** The coat already has a tier whose stream
is built: it drew it last frame. Drawing it a few frames longer shows nothing new and needs nothing
built, where a coarse-stride prebuild would itself be a build in the crossing frame, and a card
floor would be a visible step down before the step up. So `ResolveRestPreparation` rewrites the
request to the tier recorded for that coat (`m_DrawnTiers`, by `ArrivalKey`; recorded each time
the coat acquires a tier for its draw, a herd mate taking a stream another coat integrated too): its
representation, LOD level, visibility and shadow steps and build settings. Only while that tier's
stream is still built: one the cache evicted in the meantime leaves nothing to keep, and the new
tier is then a first build (staged, inline) with the queue healthy -- an expected build, not a
queue failure. The rewrite happens in `ResolveStreamingRequest`,
the hook residency streaming already uses to put a coat on its floor, so everything downstream
(deformation, cross-fade, demotion, stats) sees the tier the coat actually draws. A fading coat's
outgoing copy is skipped: it draws the tier being left. When the request is rewritten to that
same tier, Scene's existing "both tiers on the same floor" check drops the partner, so the
cross-fade starts once the new stream exists. The pass also marks the request it kept
(`GroomStrandRequest::RestStreamHeld`): Scene then drops the partner whatever the two builds say,
and keeps the coat's fade state on the kept tier even on a frame whose hand-over was refused for
want of a slot, so the hand-over is decided when the new tier exists. The kept request carries the
coat settings that tier was built with: a coat slider being dragged changes the digest, and the old
stream's pose segments must not be built from the new coat.

**Why the residency queue.** `FRepresentationLoadQueue` already runs CPU preparation on task
workers with cancellation, a start gate for tests and staging accounting, and
`PrepareGroomGeometry` already produced a bound coat's rest stream in it. What the main thread
still did after a streamed preparation was walk every vertex again: the stream's reach and the
caster's order and local boxes. The payload now carries those (`GroomPreparedCaster`, `MaxReach`,
`MaxRadius`), built from the walk's own measures, so both residency streaming and this path
integrate with buffer creation only. The caster's pose depends on the guide influence table, which
an eager scene resolves in `SimulateGroomGuides`, after the preparation was queued. The payload
keeps the strand order and local boxes the pose was built from, so a request carrying another table
re-poses per strand (`RepositionGroomCaster`) instead of walking the vertices. Resolving the table
earlier in Scene was tried and reverted: the pass counts a coat as simulated when the request
carries a table, and a zero guide budget then still counted as simulated.

**Why the vertices are uploaded over several frames.** The first version built a prepared
stream's vertex buffer with one `VertexBuffer::CreateImmutable` from the payload. In the
acceptance capture that cost the main thread 49 and 56 ms for the two horse coats, and 928 ms for
a 248 MiB stride-1 stream (a contended run, but the inline build of the same stream never came
close). The inline build had always sent its vertices in 16 MiB chunks through two staging buffers
(`ImmutableVertexBufferUpload`, #1608). A prepared stream now goes the same way, at most
`kRestUploadBytesPerFrame` (32 MiB) a frame, from `AdvanceRestUploads` at the top of `Execute`
before anything is bound: on Vulkan an upload is a recorded copy, which a rendering scope cannot
hold. The coat keeps its previous tier until the last chunk is sent, and the frame that draws the
new tier builds only its index buffers and the caster.

**The evidence suites build inline.** `RendererAttachedTest` turns the worker path off
(`SetRestPreparationOnWorker(false)`) and back on at teardown. With it on, a walking coat's tier
changes landed on whichever frame the workers finished, and repeat captures of the same frame of
the walk differed (`ActiveVisualLeversChangeTheMovingLongCoat`'s repeat floor went from under 3 %
to 8.8 %). `GroomRestPreparationEvidenceTest` turns it on and asserts the worker path on both
backends and all three paths. The acceptance captures and the editor run it as shipped.

**Measured.** Release, RTX 4090, `acceptance-deferred`, night runs on a quiet box (2026-11-30,
`e8a58b67a`, with #1895's coat bakes on a worker too). Before is `aac1c0447`. Two runs per arm,
alternating:

| host | camera | max frame before | max frame after | what the after maximum is |
|---|---|---:|---:|---|
| Vulkan editor | coats-closeup | 337, 352 ms | 152, 161 ms | drift rebakes of the walking horses forced over the cost budget (#1818) |
| Vulkan editor | population-dolly | 294, 292 ms | 82, 83 ms | a first rest-stream build |
| GL test host | coats-closeup | 411, 413 ms | 272 ms | a coat's first build as it arrives (#1591, inline by design) |
| GL test host | population-dolly | 223, 234 ms | 307 ms | arrivals' first builds and coat bakes (below) |

The second GL after run had its median doubled by something on the box and is not counted.

**The GL population-dolly maximum is not the worker path's.** The same binary with the worker paths
off (`OLO_BENCH_INLINE_GROOM_PREPARATION`, test binary only) reads 423 and 424 ms there and 287 ms
with them on; coats-closeup 343-355 ms off, 155 ms on. What the before arm lacks is tier changes:
this base demotes coats to cards for the strand cache's budget (#1660, rule 19 of
[groom-representation-lod.md](groom-representation-lod.md)), 3-4 times a run, which `aac1c0447`
predates. Each demotion and release is a tier change: with the worker paths off, dolly frame 54
builds a rest stream inline (162 ms) and bakes a coat (77 ms), 423 ms; with them on, 50 ms. What
stays in the after maxima is coats arriving (a first build, and a coat volume with nothing to draw
meanwhile), inline by design.

**What stays inline, and why.** A coat's first build has no tier to keep, and neither has a coat
whose previous tier's stream was evicted before it changed tier. It stays #1591's staged
build: one new rest stream a frame, and the coat is neither drawn nor cast until it is built, which
`GroomsAwaitingBuild` and the scene-load wait already account for. A worker preparation for it
would change only when it appears.

**Lifetime.** The worker captures the groom, binding and influence table by reference count and the
build settings by value, nothing of the entity, the scene or the pass. A preparation no coat asked
for this frame or the last (the coat left, was destroyed, or changed tier again) is cancelled: a
queued one never runs and returns its staging at once, a running one is abandoned and reaped when
its worker returns. The one frame of grace is for a frame with several views, where one that does
not draw the coat may run before the one that does. Pending streams never enter `m_RestStreams`,
so the cache budget, the memory walk and #1660's demotions count only streams that exist. The pass
tracks at most two preparations (`kRestPreparationsInFlight`, over its unfailed entries) from the
queue to the frame that builds them (each holds its whole vertex array until then), and builds one
prepared stream a frame. A running one it cancels leaves that count at once but keeps its task and
staging until its worker returns, so for a while more workers than two may hold staging: the
queue's and the host's staging budgets bound that, not this cap. A coat whose preparation the queue refuses for want of staging keeps its tier and asks again; only a stopped or failed queue, or a stream larger than the whole staging budget (the queue's or the host's: it would never fit, however long it waited), builds the new tier inline. The drawn tiers are keyed
by wearer (`ArrivalKey`), like #1660's demotions; the preparations by stream (`RestStreamKey`), so
two wearers asking for one stream share one preparation, which is cancelled only once neither asks
for it. `DropWorldCache` drops both on a scene switch. The tier a coat keeps is
re-found by its representation each frame and used only if it is the same LOD level, so a level
vector replaced under the groom never hands the request a freed pointer.

**Pinned by.** `GroomRestPreparationEvidenceTest` (GL and Vulkan processes), with the worker held
behind the queue's start gate:
- `ACoatChangingTierKeepsItsTierUntilTheWorkerHasBuiltTheNext`: on each path, the frames after a
  budget change draw the old strand count with no stream built, the coat changes tier once the gate
  opens, and the waiting frame matches the settled one.
- `ACoatDestroyedWhileItsNextTierIsPreparedDropsThePreparation`: the preparation is dropped with
  its staging, and nothing is built from it.

## Measured (#1427)

`GroomAnimalsAcceptanceEvidenceTest.CostScalesAcrossAHerd`, Release, RTX 4090, 1280x720, Forward,
TAA on, same box and session for both arms (sibling builds were running, which is why the "before"
GPU times are about 3x the issue's table; the ratios are the finding):

| herd, scheduler off | GroomPass GPU ms | wall ms/frame | CPU build ms | upload MiB/frame |
|---|---|---|---|---|
| 3 | 1023 -> 120 | 1106 -> 187 | 313 -> 6.5 | 375 -> 11 |
| 7 | 1261 -> 185 | 1471 -> 297 | 502 -> 11 | 595 -> 18 |
| 12 | 1077 -> 61 | 1274 -> 194 | 467 -> 10.5 | 459 -> 17 |

- **The upload was ~90% of the pass's GPU time.** With the old path's refill skipped (a scratch
  lever, drawing a stale pose), GroomPass fell from 1023 ms to 88 ms on the 3-animal herd. What
  remains after #1427 (61-185 ms) is that draw: the strand shading itself, not the deformation.
- **GPU and CPU paths render the same pixels**: 0 px differ on GL in all nine {Forward, Forward+,
  Deferred} x {front, oblique, side} cells and on Vulkan in the pass suite (second frame, i.e. a
  refill), against a 9 000-49 000 px negative control.
- **The dog's CPU frame (#1533, live GL, 1920x1080)** fell from 22-28 ms to 11-12 ms with the
  roots on the GPU, the guide solver and stand-in expansion in parallel, and the ~18 MB root array
  recycled through `Renderer3D::TakePooledGroomRootTransforms` instead of allocated every frame.
